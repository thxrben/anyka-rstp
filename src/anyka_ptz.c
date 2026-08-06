/*
 * See anyka_ptz.h for the safety rationale behind this module's design
 * (small relative moves only, hard-capped, always re-reads position
 * before moving rather than trusting a stale value).
 *
 * ioctl protocol (device-specific, implemented directly in anyka_ipc, no
 * separate SDK library - see ../docs/ptz_motors.md):
 *   0x40046d00 = INIT/CONFIGURE (5x int32: target, param2, 0x1000 constant
 *                flag, param3, 0 - cycle-steps/degree-range calibration
 *                data baked in by the real firmware, NOT reproduced here,
 *                see anyka_ptz_init's comment)
 *   0x40046d40 = MOVE (int32 target step position)
 *   0x40046d42 = STOP (ioctl with NULL arg)
 *   0x40046d43 = READ STATUS/POSITION (multi-word output; this project
 *                only reads the first int32, the current step position)
 */
#include "anyka_ptz.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PTZ_IOCTL_INIT 0x40046d00
#define PTZ_IOCTL_MOVE 0x40046d40
#define PTZ_IOCTL_STOP 0x40046d42
#define PTZ_IOCTL_STATUS 0x40046d43

/* Hard cap, independent of whatever a caller requests - see anyka_ptz.h's
 * safety note. Chosen conservatively small (the real firmware's own
 * cycle-step-count is unknown to us - see below - so this is a step COUNT
 * cap, not a degree cap; how many degrees this actually corresponds to is
 * unverified until a real read-position/move/read-position round trip is
 * observed on hardware). Deliberately NOT exposed as a runtime-configurable
 * value - change the constant and rebuild if it ever needs to change, so
 * there's no accidental way to raise it at runtime. */
#define ANYKA_PTZ_MAX_STEPS_PER_MOVE 20

static const char *PTZ_DEV_PATH[2] = {
    "/dev/motor0", /* ANYKA_PTZ_AXIS_PAN */
    "/dev/motor1", /* ANYKA_PTZ_AXIS_TILT */
};

static int g_fd[2] = {-1, -1};

int anyka_ptz_init(void) {
    for (int i = 0; i < 2; i++) {
        g_fd[i] = open(PTZ_DEV_PATH[i], O_RDWR);
        if (g_fd[i] < 0) {
            fprintf(stderr, "anyka_ptz: open(%s) failed: %s\n", PTZ_DEV_PATH[i],
                    strerror(errno));
            for (int j = 0; j < i; j++) {
                close(g_fd[j]);
                g_fd[j] = -1;
            }
            return -1;
        }
    }
    /* Deliberately NOT sending PTZ_IOCTL_INIT here. The real firmware's
     * init params (cycle-step-count, degree-range) are device-specific
     * calibration constants we don't have an independently-verified
     * source for - inventing our own values would be exactly the kind of
     * guess this module's whole design tries to avoid. anyka_ipc, which
     * runs alongside this POC (see README.md), already sends this once at
     * its own startup - as long as it's running, the driver should
     * already be configured. If anyka_ipc is NOT running when this is
     * called, move/read-status calls below may simply fail (returning -1,
     * logged) rather than doing anything unsafe - that failure mode is
     * acceptable; guessing init parameters to work around it is not. */
    fprintf(stderr, "anyka_ptz: opened %s and %s (relying on anyka_ipc's own "
                     "prior INIT ioctl, not sending our own)\n",
            PTZ_DEV_PATH[0], PTZ_DEV_PATH[1]);
    return 0;
}

int anyka_ptz_read_position(AnykaPtzAxis axis, int *steps_out) {
    if (g_fd[axis] < 0) {
        fprintf(stderr, "anyka_ptz: read_position(axis=%d) - not initialized\n", axis);
        return -1;
    }
    /* Real status output is multi-word (confirmed from
     * platform_ptz_issue_move's decompile reading at least two words from
     * it) - over-allocate to be safe, we only read the first word. */
    int32_t status[8];
    memset(status, 0, sizeof(status));
    if (ioctl(g_fd[axis], PTZ_IOCTL_STATUS, status) != 0) {
        fprintf(stderr, "anyka_ptz: STATUS ioctl failed on axis=%d: %s\n", axis,
                strerror(errno));
        return -1;
    }
    *steps_out = status[0];
    return 0;
}

int anyka_ptz_stop(AnykaPtzAxis axis) {
    if (g_fd[axis] < 0) {
        fprintf(stderr, "anyka_ptz: stop(axis=%d) - not initialized\n", axis);
        return -1;
    }
    if (ioctl(g_fd[axis], PTZ_IOCTL_STOP, NULL) != 0) {
        fprintf(stderr, "anyka_ptz: STOP ioctl failed on axis=%d: %s\n", axis,
                strerror(errno));
        return -1;
    }
    return 0;
}

int anyka_ptz_move_relative(AnykaPtzAxis axis, int delta_steps) {
    if (g_fd[axis] < 0) {
        fprintf(stderr, "anyka_ptz: move_relative(axis=%d) - not initialized\n", axis);
        return -1;
    }

    if (delta_steps > ANYKA_PTZ_MAX_STEPS_PER_MOVE) {
        fprintf(stderr, "anyka_ptz: clamping requested delta %d to max +%d\n", delta_steps,
                ANYKA_PTZ_MAX_STEPS_PER_MOVE);
        delta_steps = ANYKA_PTZ_MAX_STEPS_PER_MOVE;
    } else if (delta_steps < -ANYKA_PTZ_MAX_STEPS_PER_MOVE) {
        fprintf(stderr, "anyka_ptz: clamping requested delta %d to max -%d\n", delta_steps,
                ANYKA_PTZ_MAX_STEPS_PER_MOVE);
        delta_steps = -ANYKA_PTZ_MAX_STEPS_PER_MOVE;
    }

    int current_steps;
    if (anyka_ptz_read_position(axis, &current_steps) != 0) {
        fprintf(stderr, "anyka_ptz: move_relative(axis=%d) aborted - could not read "
                        "current position first\n", axis);
        return -1;
    }

    /* Matches platform_ptz_issue_move's own observed behavior: stop any
     * in-progress move before issuing a new target (its decompile issues
     * STOP if the motor reports itself as currently moving). We don't
     * have a confirmed "is moving" bit from the status read, so just
     * unconditionally stop first - harmless if it was already stopped. */
    anyka_ptz_stop(axis);

    int32_t target = (int32_t)(current_steps + delta_steps);
    fprintf(stderr, "anyka_ptz: axis=%d current=%d delta=%d target=%d\n", axis, current_steps,
            delta_steps, target);

    if (ioctl(g_fd[axis], PTZ_IOCTL_MOVE, &target) != 0) {
        fprintf(stderr, "anyka_ptz: MOVE ioctl failed on axis=%d: %s\n", axis, strerror(errno));
        return -1;
    }
    return 0;
}

void anyka_ptz_deinit(void) {
    for (int i = 0; i < 2; i++) {
        if (g_fd[i] >= 0) {
            close(g_fd[i]);
            g_fd[i] = -1;
        }
    }
}
