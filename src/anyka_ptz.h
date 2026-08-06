/*
 * PTZ (pan/tilt) motor control via /dev/motor0 (pan/horizontal) and
 * /dev/motor1 (tilt/vertical) - a device-specific ioctl protocol
 * implemented directly in anyka_ipc (no separate SDK library), fully
 * reverse-engineered in ../docs/ptz_motors.md and SDK_API_NOTES.md.
 *
 * SAFETY (read this before changing anything here): these servos have NO
 * physical safety stops. No confirmed software- or kernel-side range clamp
 * was found during reverse-engineering - if one exists at all, it's
 * somewhere inside the kernel driver behind the ioctl boundary, unverified.
 * Every move this module allows is small, relative to a freshly-read
 * current position (never a raw caller-supplied absolute target), and
 * hard-capped at ANYKA_PTZ_MAX_STEPS_PER_MOVE regardless of what's
 * requested. Do not add a way to bypass that cap without a confirmed,
 * documented reason.
 */
#ifndef ANYKA_PTZ_H
#define ANYKA_PTZ_H

typedef enum {
    ANYKA_PTZ_AXIS_PAN = 0,  /* /dev/motor0, horizontal */
    ANYKA_PTZ_AXIS_TILT = 1, /* /dev/motor1, vertical */
} AnykaPtzAxis;

/* Opens /dev/motor0 and /dev/motor1. Deliberately does NOT send the INIT
 * ioctl (0x40046d00) itself - see anyka_ptz.c's header comment for why
 * (the real init params encode device-specific calibration data we don't
 * have an independently-verified source for, and anyka_ipc, which runs
 * alongside this POC, already sends it once at its own startup). Returns
 * 0 on success, -1 on failure (e.g. device busy). */
int anyka_ptz_init(void);

/* Read-only, zero movement risk - just an ioctl(fd, 0x40046d43, ...) read.
 * Returns 0 on success with *steps_out set, -1 on failure. */
int anyka_ptz_read_position(AnykaPtzAxis axis, int *steps_out);

/* Moves `axis` by `delta_steps` relative to a position read FRESH at the
 * start of this call (never trusts a caller's/caller's own stale idea of
 * "current position" - so a wrong assumption can't silently compound
 * across repeated calls). `delta_steps` is clamped to
 * +/-ANYKA_PTZ_MAX_STEPS_PER_MOVE regardless of the requested value.
 * Issues STOP first if the motor reports itself as already moving
 * (matches the real firmware's own platform_ptz_issue_move behavior).
 * Returns 0 on success, -1 on failure. */
int anyka_ptz_move_relative(AnykaPtzAxis axis, int delta_steps);

/* Immediately issues the STOP ioctl (0x40046d42). Safe to call any time,
 * including when nothing is moving - use this as an emergency stop. */
int anyka_ptz_stop(AnykaPtzAxis axis);

void anyka_ptz_deinit(void);

#endif /* ANYKA_PTZ_H */
