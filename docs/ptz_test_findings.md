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

*(more entries appended below as testing continues)*
