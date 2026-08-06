# PTZ Motor Control — `/dev/motor0`/`/dev/motor1`

Unlike video/audio, PTZ has **no separate Anyka SDK library** on this
device - the real firmware (`anyka_ipc`) implements it directly via a
device-specific ioctl protocol against `/dev/motor0` (pan/horizontal) and
`/dev/motor1` (tilt/vertical), backed by a real kernel module (`ak_motor`,
confirmed loaded via `lsmod`, probed for both axes from devicetree nodes
`anyka,ak39ev330-motor0`/`-motor1`, major device number 248).

**Read this whole file before touching `src/anyka_ptz.c`.** These servos
have no physical safety stops, and reverse-engineering found no confirmed
software or kernel-side range clamp - see "Safety findings" below.

## ioctl protocol

| ioctl | Purpose |
|---|---|
| `0x40046d00` | INIT/CONFIGURE - 5×`int32`: `{init_pos, max_range, 0x1000 (constant flag), cur_pos, 0}`. Sent once, normally by `anyka_ipc` at its own startup. |
| `0x40046d40` | MOVE - `int32` target step position. |
| `0x40046d42` | STOP - `ioctl(fd, 0x40046d42, NULL)`, cancels an in-progress move. |
| `0x40046d43` | READ STATUS/POSITION - multi-word output; this project only reads the first word (current step position). |

Position is step-based, not degree-based - the real firmware converts via
`steps * 360 / cycle_steps` float math. **`cycle_steps` (steps per
degree/full rotation) is not confirmed** - it's computed internally in
`anyka_ipc` via float math, not a fixed constant found in the decompile,
and has not been independently determined. This means: raw step counts
reported by this project's `anyka_ptz_read_position`/ONVIF `GetStatus`
cannot currently be translated into real-world degrees.

## Safety findings (from full Ghidra reverse-engineering, 2026-08-06)

- `platform_ptz_pan_to` gates all *userspace* (`anyka_ipc`) movement
  behind a `_calibrated` flag. `platform_ptz_calibrate` is the only
  setter:
  - **Normal case** (intact `/etc/config/ptzpos.txt`): pure flag-set, no
    motor movement.
  - **Fallback case** (first boot / missing-corrupt `ptzpos.txt` /
    factory-reset routine): a **blind, open-loop sweep** - drives each
    axis through its full configured range in both directions, then to a
    configured default/home degree (pan 355°/175° default, tilt
    65°/15° default). **No encoder/limit-switch/hall-sensor feedback
    found anywhere in the PTZ code** - purely dead-reckoned from the
    driver's self-reported step count.
- **The actual move-issuing functions
  (`platform_ptz_issue_move`/`platform_ptz_issue_move_relative`) have
  ZERO software range clamp** - confirmed via full decompile. A malformed
  ONVIF `AbsoluteMove` value propagates uncapped straight to the ioctl in
  the real firmware.
- **Whether the kernel driver enforces a range independently of userspace
  is unconfirmed** - the driver binary itself isn't present in this
  project's Ghidra project to inspect, only userspace `anyka_ipc`.
- There is a documented "home position" concept (the default-degree
  constants above, plus real ONVIF `GotoHomePosition`/`SetHomePosition`
  handlers in `anyka_ipc`) but it's a *stored coordinate*, not a
  physically-sensed reference.

## This project's approach (`src/anyka_ptz.c`)

Given the above, `anyka_ptz.c` is deliberately more conservative than
even the real firmware's own direct move path:

- Every move is computed relative to a **freshly-read current position**
  (never a stale/caller-supplied absolute target).
- Every move is **hard-capped** at a small step count
  (`ANYKA_PTZ_MAX_STEPS_PER_MOVE`), regardless of what's requested, with
  no runtime way to raise the cap.
- The INIT ioctl is **deliberately never sent** by this project - doing
  so would require guessing `cycle_steps`/range constants we don't have a
  verified source for, exactly the kind of guess this project avoids
  everywhere else.

## Live test results

See `ptz_test_findings.md` for the full log. Summary: with the INIT ioctl
never sent this boot (since `anyka_ipc` isn't running), MOVE ioctls at
multiple step counts (1 and 20, the current hard cap) on both axes were
all accepted without error but produced **zero observable position
change and zero kernel log output** - most likely because the driver
requires INIT before it will act on MOVE, and silently declines rather
than erroring when unconfigured. Real PTZ movement through this project
remains unconfirmed as of that test.

## Related

- `ptz_test_findings.md` - the live-test log.
- `../SDK_API_NOTES.md`'s PTZ section - the original, more detailed
  Ghidra findings (function addresses, ONVIF handler call chains).
- [[rtsp-poc-vi-dev-attr-crash-fix]] memory, rounds 24-25 - full session
  narrative.
