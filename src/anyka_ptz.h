/*
 * PTZ (pan/tilt) motor control via /dev/motor0 (pan/horizontal) and
 * /dev/motor1 (tilt/vertical) - a device-specific ioctl protocol
 * implemented directly in anyka_ipc (no separate SDK library), fully
 * reverse-engineered in ../docs/ptz_motors.md and SDK_API_NOTES.md.
 *
 * SAFETY: these servos have NO physical safety stops, and no confirmed
 * software- or kernel-side range clamp was found during
 * reverse-engineering (see docs/ptz_motors.md). Per explicit user
 * request (2026-08-06) the step-count cap this module previously
 * enforced has been removed, so callers are responsible for sane
 * values - this module's only remaining built-in safeguard is computing
 * every move relative to a freshly-read current position (never a raw
 * caller-supplied absolute target), so a stale assumption about "current
 * position" can't silently compound across repeated calls.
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

/* Moves `axis` by `delta_steps` (positive = physically correct
 * "positive" direction per-axis, e.g. pan right - see anyka_ptz.c's
 * AXIS_SIGN comment for the pan-is-wired-backwards correction applied
 * internally) relative to a position read FRESH at the start of this
 * call (never trusts a caller's/caller's own stale idea of "current
 * position" - so a wrong assumption can't silently compound across
 * repeated calls). No cap on `delta_steps` - caller's responsibility
 * (see SAFETY note above). Issues STOP first if the motor reports itself
 * as already moving (matches the real firmware's own
 * platform_ptz_issue_move behavior). Returns 0 on success, -1 on
 * failure. */
int anyka_ptz_move_relative(AnykaPtzAxis axis, int delta_steps);

/* ONVIF ContinuousMove semantics: drives `axis` toward a far-away target
 * in the given direction (+1, -1, or 0 to just stop; physically-correct
 * direction per axis, see anyka_ptz_move_relative's comment) and keeps
 * going until anyka_ptz_stop is called - unlike anyka_ptz_move_relative,
 * this is NOT a single bounded nudge, it's meant for "move while a
 * button is held, stop on release" callers (e.g. an ONVIF PTZ client).
 * A repeated call with the SAME direction as an already-in-flight move
 * is a cheap no-op (does not stop-and-restart the motor) - real clients
 * commonly resend ContinuousMove periodically during one held
 * button-press, and restarting the motor on every resend caused visible
 * wobble. Returns 0 on success, -1 on failure. */
int anyka_ptz_move_continuous(AnykaPtzAxis axis, int direction);

/* Immediately issues the STOP ioctl (0x40046d42). Safe to call any time,
 * including when nothing is moving - use this as an emergency stop. */
int anyka_ptz_stop(AnykaPtzAxis axis);

void anyka_ptz_deinit(void);

#endif /* ANYKA_PTZ_H */
