/*
 * Standalone PTZ diagnostic CLI - deliberately separate from the main RTSP
 * server so a live motor test can be run and observed in isolation, one
 * small step at a time, without any other process/thread activity
 * involved. See anyka_ptz.h for the safety rationale (small relative
 * moves only, hard-capped, always re-reads position before moving).
 *
 * Usage:
 *   ptz_test read                    - read both axes' current position (zero risk)
 *   ptz_test move <pan|tilt> <steps>  - bounded relative move (see anyka_ptz.h's cap)
 *   ptz_test stop <pan|tilt>          - emergency stop
 */
#include "anyka_ptz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parse_axis(const char *s, AnykaPtzAxis *axis_out) {
    if (strcmp(s, "pan") == 0) {
        *axis_out = ANYKA_PTZ_AXIS_PAN;
        return 0;
    }
    if (strcmp(s, "tilt") == 0) {
        *axis_out = ANYKA_PTZ_AXIS_TILT;
        return 0;
    }
    return -1;
}

static void usage(const char *argv0) {
    fprintf(stderr,
            "Usage:\n"
            "  %s read\n"
            "  %s move <pan|tilt> <steps>\n"
            "  %s stop <pan|tilt>\n",
            argv0, argv0, argv0);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }

    if (anyka_ptz_init() != 0) {
        fprintf(stderr, "ptz_test: init failed, aborting\n");
        return 1;
    }

    int ret = 0;

    if (strcmp(argv[1], "read") == 0) {
        int pan_steps, tilt_steps;
        int pan_ret = anyka_ptz_read_position(ANYKA_PTZ_AXIS_PAN, &pan_steps);
        int tilt_ret = anyka_ptz_read_position(ANYKA_PTZ_AXIS_TILT, &tilt_steps);
        if (pan_ret == 0) {
            printf("pan: %d steps\n", pan_steps);
        } else {
            printf("pan: READ FAILED\n");
            ret = 1;
        }
        if (tilt_ret == 0) {
            printf("tilt: %d steps\n", tilt_steps);
        } else {
            printf("tilt: READ FAILED\n");
            ret = 1;
        }
    } else if (strcmp(argv[1], "move") == 0) {
        if (argc != 4) {
            usage(argv[0]);
            anyka_ptz_deinit();
            return 1;
        }
        AnykaPtzAxis axis;
        if (parse_axis(argv[2], &axis) != 0) {
            fprintf(stderr, "ptz_test: unknown axis '%s'\n", argv[2]);
            anyka_ptz_deinit();
            return 1;
        }
        int delta = atoi(argv[3]);
        if (anyka_ptz_move_relative(axis, delta) != 0) {
            printf("move: FAILED\n");
            ret = 1;
        } else {
            printf("move: issued (see stderr log for clamped delta/target)\n");
        }
    } else if (strcmp(argv[1], "stop") == 0) {
        if (argc != 3) {
            usage(argv[0]);
            anyka_ptz_deinit();
            return 1;
        }
        AnykaPtzAxis axis;
        if (parse_axis(argv[2], &axis) != 0) {
            fprintf(stderr, "ptz_test: unknown axis '%s'\n", argv[2]);
            anyka_ptz_deinit();
            return 1;
        }
        if (anyka_ptz_stop(axis) != 0) {
            printf("stop: FAILED\n");
            ret = 1;
        } else {
            printf("stop: issued\n");
        }
    } else {
        usage(argv[0]);
        ret = 1;
    }

    anyka_ptz_deinit();
    return ret;
}
