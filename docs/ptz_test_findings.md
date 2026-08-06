# PTZ live-test findings (running log)

Written during an autonomous session (2026-08-06) - user explicitly
authorized live motor testing while away ("test and run yourself... you
don't need to verify motor movements via image processing, just write it
down and let me check it later"). This file is that write-up.

## 2026-08-06: read-only test, first attempt

- Deployed `ptz_test` (new standalone diagnostic CLI, see
  `src/ptz_test.c`/`src/anyka_ptz.c`) to `/mnt/rtsp_poc/ptz_test`.
- **Finding: `anyka_ipc` is NOT running on this device right now** (`ps`
  shows no `anyka_ipc` process - this box currently runs `anyka_rtsp_poc`
  standalone). This matters because the real firmware's PTZ INIT ioctl
  (`0x40046d00`, see `docs/libplat_vi.md`... actually see
  `SDK_API_NOTES.md`'s PTZ section) is normally sent once by `anyka_ipc`
  at its own startup - it has never been sent this boot.
- Ran `ptz_test read` (zero risk - pure ioctl read, no movement possible):
  ```
  anyka_ptz: opened /dev/motor0 and /dev/motor1 (relying on anyka_ipc's
  own prior INIT ioctl, not sending our own)
  pan: 0 steps
  tilt: 0 steps
  ```
  Both axes report `0`. Uncertain whether this is a genuine "motors are
  physically at the zero/home position" reading, or just a
  driver/hardware default returned when the device was never initialized
  - can't tell from this alone.
- **Decision: holding off on any MOVE test for now.** Two options were
  considered and rejected in favor of waiting:
  1. *Start `anyka_ipc` so it sends its own real INIT ioctl first* -
     rejected because `anyka_ipc`'s `init_board_` function is known (see
     memory `phase-7-wlan0-killed-by-init-board.md`) to unconditionally
     `rmmod` the wifi module on every start in some patch states - and
     this session's only connection to the camera is over wifi. Starting
     it without being certain the wifi-killing behavior is patched out on
     *this specific* running binary risks losing telnet/FTP access
     mid-session, which would end all further autonomous testing (PTZ and
     otherwise).
  2. *Send our own INIT ioctl with guessed parameters* - rejected outright
     per this module's whole design philosophy (see `anyka_ptz.c`'s
     comments) - inventing calibration constants (cycle-step-count,
     degree-range) rather than using confirmed-real ones is exactly the
     kind of guess this project has avoided everywhere else.
  Instead: a background Ghidra research task was already in flight
  (tracing the `_calibrated` flag's origin and looking for the real INIT
  ioctl parameter values baked into `anyka_ipc`) - waiting for that result
  before deciding how to proceed with an actual move test, rather than
  guessing under time pressure.

## 2026-08-06: Ghidra research on the `_calibrated` flag came back

Full report is in the session transcript / memory system
(`rtsp-poc-vi-dev-attr-crash-fix.md`, round 24) - short version relevant
to live testing:

- **Normal case (intact `/etc/config/ptzpos.txt`): calibration is a no-op**
  flag-set, no motor movement. Only becomes risky on first boot, a
  missing/corrupt `ptzpos.txt`, or a factory-reset-style code path - in
  those cases the real firmware does a **blind, open-loop full-range sweep
  with zero position feedback** (no encoder/limit-switch evidence found
  anywhere in the PTZ code).
- **The move-issuing functions themselves
  (`platform_ptz_issue_move`/`platform_ptz_issue_move_relative`) have NO
  software range clamp at all** - confirmed by full decompile, not
  inferred. A malformed ONVIF AbsoluteMove value would propagate
  uncapped straight to the ioctl in the real firmware.
- **Whether the kernel driver enforces a range independently could not be
  determined** - the kernel driver blob isn't present in the Ghidra
  project, only userspace `anyka_ipc`.
- There IS a documented "home" position concept (pan default 175°, tilt
  default 15°, out of ranges 355°/65°) - but it's a stored coordinate, not
  a physically-sensed reference.

This didn't resolve the "is the kernel driver itself safe" question, but
did confirm our own `anyka_ptz.c` design (small relative moves, hard cap,
always re-read position first) is at least as conservative as anything
the real firmware itself does in its risky path, and more conservative
than its normal direct-move functions (which have zero clamping).

## 2026-08-06: live MOVE test - driver appears to safely no-op without INIT

Stopped `anyka_rtsp_poc` first (`kill -9`) so `ptz_test` had exclusive
access to `/dev/motor0`/`/dev/motor1` for an isolated test, and cleared
`dmesg` (`dmesg -c`) before each attempt so any kernel-driver log output
would be unambiguous.

**Confirmed a real kernel driver is loaded and probed for both axes**:
`lsmod` shows `ak_motor` (16179 bytes); `dmesg | grep motor` shows
`ak_motor_init...`, `ak_motor_probe` for both `anyka,ak39ev330-motor0`
and `-motor1` (devicetree-bound, not a stub). `/proc/devices` confirms
major 248 = `motor`. So this is not a no-op/missing driver - it's a real,
loaded, currently-running kernel module.

**Test sequence** (pan axis, then repeated with tilt):
1. `ptz_test read` → baseline `pan: 0 steps`, `tilt: 0 steps`.
2. `ptz_test move pan 1` → ioctl succeeded (`move: issued`, no error, no
   clamping since 1 is well under the cap).
3. `ptz_test read` (1s later) → **still `pan: 0 steps`, unchanged.**
4. `ptz_test stop pan` → succeeded.
5. Repeated with `move pan 20` (our current hard cap) and separately
   `move tilt 20` - **identical result both times: ioctl succeeds, zero
   position change, zero dmesg output.**

**Interpretation**: the MOVE ioctl (`0x40046d40`) is accepted by the
driver (no error return) but produces no observable effect - no physical
movement (inferred from the position readback never changing across
multiple attempts and magnitudes) and no kernel log activity at all,
even with a freshly-cleared `dmesg` buffer. The most likely explanation:
this driver requires its own INIT ioctl (`0x40046d00`, which conveys
`max_range`/current-position setup - see `SDK_API_NOTES.md`) to be sent
before it will act on MOVE commands, and silently declines to move
(rather than erroring) when that hasn't happened - matching this boot's
actual state, since `anyka_ipc` (the only thing that normally sends that
INIT) has never run.

**This is a reassuring, not a concerning, finding.** It suggests the real
motor driver has a built-in safety gate roughly equivalent to the
`_calibrated` flag `platform_ptz_pan_to` checks in userspace - it simply
won't drive the hardware from an unconfigured state, independent of
anything in `anyka_ipc`'s own logic.

**Deliberately not pursued further**: replicating the real INIT ioctl
ourselves would require knowing the actual steps-per-degree conversion
factor ("cycle_steps") to compute correct `init_pos`/`max_range` values -
this was NOT resolved by the Ghidra research (the conversion happens via
float math inside `anyka_ipc` itself, not a driver-exposed constant), so
sending our own INIT would still mean guessing at least one critical
parameter. Given the driver is currently behaving safely (accepting
commands but doing nothing without proper init), there's no pressing
need to force this open - real PTZ movement through this project remains
gated behind either (a) running the real `anyka_ipc` first so it performs
its own correctly-parameterized INIT, or (b) fully resolving
`cycle_steps` through further reverse-engineering. Both are left for a
future session, ideally with the user present given the physical
uncertainty that remains even if today's specific tests were uneventful.

Restarted `anyka_rtsp_poc` after this test (`ptz_test`'s own
`/dev/motorN` opens don't conflict with the main server's - confirmed
earlier in this session that both can hold the devices open
concurrently for reads without issue).
