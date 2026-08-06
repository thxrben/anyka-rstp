# Camera Hardware Reference

Consolidated hardware facts about this Tuya IPC camera, confirmed via a
mix of on-device inspection (`lsmod`, `dmesg`, `/proc`, `/sys`,
`/etc/config/anyka_cfg.ini`) and Ghidra reverse-engineering of the stock
`anyka_ipc` firmware. Written as a standalone reference for anyone working
on this hardware, independent of any particular project's implementation
choices - see `docs/*.md` (per-library) and `../SDK_API_NOTES.md` for the
software/API side of things.

## SoC and OS

- **SoC**: Anyka AK3918EV331 (ARM926EJ-S core, ARM EABI5).
- **Kernel**: Linux 4.4.192V2.1, custom Anyka build (`uname -a`:
  `Linux version 4.4.192V2.1 ... #2 Fri Jan 6 00:48:26 PST 2023`).
- **libc**: uClibc 1.0.28 (`libc.so.0`) - bundles pthread/rt/dl/math
  directly, no separate `libpthread.so.0`/`librt.so.0`/`libdl.so.0`/
  `libm.so.0` exist on-device (matters for cross-compiling anything for
  this board - see `../README.md`).
- **Rootfs**: squashfs (read-only) + jffs2 (`conffs`, persistent config) +
  tmpfs overlays for patched binaries. SD card (if present) auto-mounted.

## Kernel modules (confirmed via `lsmod` on a running device)

| Module | Purpose |
|---|---|
| `atbm603x_HT20` | WiFi (Altobeam chipset), interface `wlan0` |
| `cfg80211` | WiFi regulatory/cfg80211 stack (dependency of above) |
| `ak_hcd` | Anyka USB host controller driver |
| `usbcore`, `usb_common` | Standard USB core |
| `sensor_cv2003` | Image sensor driver (one of two seen loaded) |
| `sensor_sc2336p` | Image sensor driver (the other) - which is actually in use depends on the specific board's populated sensor, detected at boot |
| `exfat` | exFAT filesystem (SD card support) |
| `ak_uio` | Userspace I/O - how `libmpi_venc.so` maps the hardware H.264 encoder's registers into userspace (`/dev/uioN`) |
| `ak_isp` | ISP (image signal processor) driver |
| `ak_ion` | ION memory allocator (DMA/contiguous buffer management - likely what backs `libplat_mem.so`'s userspace DMA pool, see `libplat_mem.md`) |
| `ak_efuse` | Hardware eFuse (likely unique device ID/calibration data) |
| `ak_i2c` | I2C bus (sensor/peripheral communication) |
| `ak_saradc` | Successive-approximation ADC |
| `ak_pwm_char` | PWM character device |
| `ak_motor` | **PTZ motor driver** - probed for both `/dev/motor0`/`/dev/motor1` from devicetree nodes `anyka,ak39ev330-motor0`/`-motor1`, major device number 248. See `ptz_motors.md`. |
| `ak_mci`, `mmc_core`, `mmc_block` | SD card (MMC/SD host controller + block layer) |
| `ak_rtc` | Real-time clock. **Not NTP-synced by default** - a freshly-booted device's clock reads near the Unix epoch until something sets it; don't rely on device-reported timestamps without checking this first. |
| `ak_pcm` | Audio PCM (ALSA-style) - underlies the mic capture path, see `libplat_ai.md` |

## Video

- **Sensor**: one of `cv2003`/`sc2336p` (I2C-attached, driver-detected at
  boot). Native resolution confirmed 1920x1080 via
  `ak_vi_get_sensor_resolution` (see `libplat_vi.md`).
- **ISP**: hardware image signal processor, driven via `libplat_isp_sdk.so`
  + `ak_isp` kernel module. Day/night profile switching
  (`ak_vi_switch_mode`) loads different embedded tuning sections
  (day/night/usr_define_1-3) from one cached sensor `.conf` file - see
  `libplat_vpss.md`.
- **Encoder**: hardware H.264, via `libakv_encode.so`/`libmpi_venc.so`.
  Register base: physical `0x20020000`, size `0x10000`, mapped through
  `ak_uio`/`/dev/uioN` (UIO node name `"video-encoder"`). See
  `libmpi_venc.md`.

## Audio

- Mic capture via `libplat_ai.so` (up to 4 input devices, `dev_id` 0-3;
  mono capture only valid on `dev_id==0`), underlying kernel audio via
  `ak_pcm`. G.711/MP3/AMR/AAC encode via `libmpi_aenc.so`. See
  `libplat_ai.md`/`libmpi_aenc.md`.

## PTZ (pan/tilt)

- `/dev/motor0` (pan/horizontal), `/dev/motor1` (tilt/vertical), backed
  by the `ak_motor` kernel driver (see above).
- Real firmware's compiled-in defaults: pan range 355° (default/home
  175°), tilt range 65° (default/home 15°) - optionally overridden by a
  per-device profile struct. **No confirmed encoder/limit-switch
  feedback** - position is dead-reckoned from the driver's self-reported
  step count. See `ptz_motors.md` for the full ioctl protocol and safety
  findings (these servos have no physical hard stops).

## GPIOs (confirmed on real hardware)

| GPIO | Function | Source |
|---|---|---|
| 42, 81 | IR-cut filter relay (dual-coil latching, pulse-driven: both low → 200ms → A=state/B=complement → 200ms → both low) | `/etc/config/anyka_cfg.ini`'s `[autoir] ircut_a_gpio_id`/`ircut_b_gpio_id` |
| 5 | IR LED illuminator (plain on/off) | Found empirically (not in any sysfs/devicetree string found in the firmware) |
| 65 | **UNKNOWN - DO NOT WRITE TO IT.** Confirmed on real hardware to crash the entire device when written to. Possibly clock/power-sequencing/watchdog-related. | Found empirically, the hard way |

## Networking

- WiFi only for wireless (no Ethernet on this specific board's normal
  path, though `dhcp_main_func`/`__eth_dhcp` code exists and is
  exercised - see `../PROJECT_STATE.md`). Station mode via
  `wpa_supplicant` + `udhcpc`; falls back to AP mode (`CloudXXX`,
  `192.168.0.1`) if station connect fails - see `../README.md`.
- Telnet (`telnetd`) and FTP (`tcpsvd ... ftpd`) available when
  `debug_uart=1` is set - no authentication required for telnet by
  default in that configuration; FTP uses `root`/`admin`.

## Storage

- Internal: squashfs (rootfs/appfs, read-only) + jffs2 (`conffs`,
  persistent config, e.g. `/etc/config/*`).
- External: SD card via `ak_mci`, exFAT-capable (`exfat` module),
  auto-mounted by the stock firmware's own `__auto_mnt` thread (a known
  source of mount conflicts if something else has already mounted the
  card externally - see `../../PROJECT_STATE.md`'s `mount_mmc_` history).

## Related

- `libplat_vi.md`, `libmpi_venc.md`, `libplat_vpss.md`, `libplat_ai.md`,
  `libmpi_aenc.md`, `libplat_mem.md` - per-library software API reference.
- `ptz_motors.md` - full PTZ ioctl protocol and safety findings.
- `../SDK_API_NOTES.md` - broader SDK reverse-engineering notes (ONVIF
  SOAP handlers, IR-cut/LED control functions, etc.), covering the parent
  `anyka_ipc`-patching project as well as this one.
