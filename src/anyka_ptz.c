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

/* Large sentinel used by anyka_ptz_move_continuous to drive toward a
 * far-away target in the requested direction - real ONVIF ContinuousMove
 * semantics are "keep moving until Stop", not a single bounded nudge, so
 * the target itself is deliberately unreachable; anyka_ptz_stop is what's
 * expected to actually halt it (matches how a client like Frigate uses
 * this: ContinuousMove on button-down, Stop on button-up). No relation to
 * the real firmware's degree-range constants (355 deg pan / 65 deg tilt,
 * see docs/ptz_motors.md) since the steps-per-degree conversion factor
 * is still unknown - this is just "far enough that a bounded hold
 * duration will never reach it". */
#define ANYKA_PTZ_CONTINUOUS_TARGET_STEPS 1000000

static const char *PTZ_DEV_PATH[2] = {
    "/dev/motor0", /* ANYKA_PTZ_AXIS_PAN */
    "/dev/motor1", /* ANYKA_PTZ_AXIS_TILT */
};

/* Pan is physically wired backwards relative to what a "positive
 * direction"/"positive delta" naively means - confirmed by the user on
 * real hardware (left/right felt inverted through ONVIF ContinuousMove).
 * Flipped here, once, at the hardware-abstraction boundary, so every
 * caller (ONVIF, ptz_test, any future RelativeMove) gets consistent,
 * physically-correct behavior without needing to know about this wiring
 * quirk itself. Tilt was not reported as inverted - left at 1. */
static const int AXIS_SIGN[2] = {
    -1, /* ANYKA_PTZ_AXIS_PAN */
    1,  /* ANYKA_PTZ_AXIS_TILT */
};

static int g_fd[2] = {-1, -1};

/* Tracks the direction a continuous move is currently driving toward per
 * axis (-1/0/+1), so a repeated ContinuousMove call in the SAME direction
 * doesn't stop-and-restart an already-in-flight move - see
 * anyka_ptz_move_continuous's comment for why that caused visible
 * wobble/jitter with clients (e.g. Frigate) that resend ContinuousMove
 * repeatedly during a single held button-press rather than once. */
static int g_continuous_direction[2] = {0, 0};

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
    g_continuous_direction[axis] = 0;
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

    delta_steps *= AXIS_SIGN[axis];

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

int anyka_ptz_move_continuous(AnykaPtzAxis axis, int direction) {
    if (g_fd[axis] < 0) {
        fprintf(stderr, "anyka_ptz: move_continuous(axis=%d) - not initialized\n", axis);
        return -1;
    }
    if (direction == 0) {
        return anyka_ptz_stop(axis);
    }
    direction *= AXIS_SIGN[axis];

    /* If we're already driving this axis in the requested direction,
     * don't stop-and-restart - just let the in-flight move continue.
     * Clients (e.g. Frigate) commonly resend ContinuousMove repeatedly
     * during a single held button-press rather than sending it once and
     * waiting for Stop - unconditionally stopping and re-issuing MOVE on
     * every one of those repeats was visibly interrupting/restarting the
     * motor each time, causing wobble/jitter instead of smooth motion. */
    if (g_continuous_direction[axis] == direction) {
        return 0;
    }

    int current_steps;
    if (anyka_ptz_read_position(axis, &current_steps) != 0) {
        fprintf(stderr, "anyka_ptz: move_continuous(axis=%d) aborted - could not read "
                        "current position first\n", axis);
        return -1;
    }

    anyka_ptz_stop(axis); /* same reasoning as move_relative; also resets
                           * g_continuous_direction[axis], reset back to
                           * `direction` right after since we ARE about to
                           * move again, unlike a real full stop */

    int32_t target = (int32_t)(current_steps +
                                (direction > 0 ? ANYKA_PTZ_CONTINUOUS_TARGET_STEPS
                                               : -ANYKA_PTZ_CONTINUOUS_TARGET_STEPS));
    fprintf(stderr, "anyka_ptz: axis=%d continuous direction=%d current=%d target=%d "
                    "(caller must send stop)\n",
            axis, direction, current_steps, target);

    if (ioctl(g_fd[axis], PTZ_IOCTL_MOVE, &target) != 0) {
        fprintf(stderr, "anyka_ptz: MOVE ioctl failed on axis=%d: %s\n", axis, strerror(errno));
        return -1;
    }
    g_continuous_direction[axis] = direction;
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
