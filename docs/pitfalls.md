# Voice pitfalls

Each item records the symptom, the root cause and the verification step.
Current interfaces are described in `docs/architecture.md` and
`docs/asterisk-sip.md`; reusable hardware adaptation notes are in
`docs/history.md`.

## 1. Do not bind the EN75xx voice stack

- Symptom: EN75xx PCM/ZSI/SLIC modules probe but the board has no usable
  FXS audio.
- Cause: the EN75xx stack targets EN751221/EN7528/EN7523 and its register
  table still contains the legacy MIPS PCM layout.
- Fix: use the shared `an758x-*` voice modules plus `le9641` or `pef32001`
  through `fxs-core`; do not load `en75xx-*` voice drivers.
- Verify: `lsmod` shows no `en75xx-*` module.

## 2. Le9641 needs the IB profile, not BB

- Symptom: the SLIC detects and profiles load, but the line stays in
  shutdown.
- Cause: the BB profile disables the charge pump; the HG5582A uses the IB
  profile.
- Fix: use `DEV_PROFILE_90V_IB_124` with the ZSI clock slot patched from
  `0x40` to `0x46`.
- Verify: `devmode` reads `0x0c`, not `0x14`.

## 3. Le9641 shutdown: SWCTRL and CALCTRL order

- Symptom: state writes are accepted but the chip remains in shutdown.
- Cause: writing `SWCTRL=0x6f` directly does not follow the required
  initialization sequence.
- Fix: leave the switcher in low-power mode (`SWCTRL=0x05`), clear
  `CALCTRL`, then set `STATE=active|codec`.
- Verify: `STATE` reads `0x23`; ring reads `0xa7` and returns to `0x04`.

## 4. PEF32001 reset order and CSI enable

- Symptom: PEF32001 probe reads `0xffff` or times out after reset, or the
  line comes up only after a lucky reload.
- Cause: releasing reset before the CSI wrapper is running leaves the
  first DXS transaction on an idle MISO line.  A single reset pulse does
  not satisfy the chip reset sequence.
- Fix: keep the required high-low-high reset pulse; enable the CSI
  transport while the SLIC is still held in reset, then release it last.
  Repeat the CSI wrapper setup after reset release.
- Verify: the log reports a valid `BINF` and firmware version, not
  `ffff`.

## 5. CSI wrapper: full frames and interface timing

- Symptom: the first CSI read succeeds and later reads drift to zero, or
  transactions return `0xffff`.
- Cause: reading fewer than ten bytes leaves trailing bytes in the wrapper
  and desynchronises the next transfer.  The wrapper also needs the
  required poll/gap timing and must be re-armed after a PCM/CSI reset.
- Fix: always clock the full ten-byte CSI frame (the first byte is the
  latency byte, payload starts at byte 1), poll CTL before the 2 us delay,
  keep the 10 us inter-byte gap, and rewrite CFG before every transaction.
  Resynchronise the wrapper after the SLIC reset.
- Keep the CSI frame IRQ-atomic; an interrupt in the middle of a frame
  leaves the shared PCM/ZSI bus occupied and audibly glitches audio.
- Verify: repeated 16-bit register reads keep their expected values after
  a fresh boot and after module reload; audio has no CSI-transfer clicks.

## 6. PEF32001 mailbox mode must be CFG=6

- Symptom: the mailbox never acknowledges commands, or command replies
  arrive only before firmware download.
- Cause: `HOST_CFG=0x84` is the download/SPI mode.  The application
  mailbox accepts commands only after the post-download `HOST_CFG=6`
  handshake (write then read back).
- Fix: follow the required initialization sequence: controller reset
  (`BCFG=0`, `HOST_CFG=0x84`, wait for `BINF`), firmware download, `CFG=6`
  write and readback, then firmware init and BBD/calibration commands.
  Two-byte non-DATA writes are padded to four bytes; mailbox DATA takes one
  32-bit word per transaction.
- Verify: `pef_dxs_spi_setup()` reports `CFG=0006` and `CFG=0x0600e704`
  caps read succeeds.

## 7. Read INT1 and INT2 separately

- Symptom: the interrupt status appears to report the same event twice,
  or INT2 is always identical to INT1.
- Cause: a four-byte CSI read returns the first 16-bit register twice on
  this hardware.
- Fix: issue two separate 16-bit reads for `HOST_INT1` and `HOST_INT2`.
  Outbox length is the high byte of `HOST_LEN` in bytes, and DATA is read
  with the full ten-byte transaction.
- Verify: debug register dumps show independent INT1/INT2 values and
  outbox messages are consumed once.

## 8. PEF32001 event IRQ and polling fallback

- Symptom: no hook/DTMF events, or an event storm/retrigger on the INT
  line.
- Cause: on XG-140G MF the PEF32001 INT output is GPIO5, active-low level.
  An edge handler that returns while the mailbox is still full retriggers
  repeatedly; a board with no `int-gpios` or a busy IRQ has no events.
- Fix: use a falling-edge threaded IRQ, drain the outbox before returning,
  and keep the level low while servicing.  If the IRQ cannot be requested,
  fall back to the polling thread (`hook_tick_ms`); `use_slic_irq=0`
  forces polling, and `int_gpio`/`int_pull_bit` are optional DT overrides.
  Only MF is validated; MD/TF are untested.
- Verify: kernel log shows `PEF32001 events on INT GPIO 5` on MF, or the
  polling message when forced; hook and DTMF events work after boot.

## 9. Firmware download and calibration timeouts

- Symptom: `/dev/fxs0` is owned by root at boot and Asterisk fails to
  open it, or calibration times out and the line stays in DISCONNECT.
- Cause: full PEF32001 firmware download on MF can take longer than the
  old 10 s permission window; calibration acknowledges `CALIBRATE` first
  and only reports completion when it returns to `DISCONNECT`.  Sending
  `ACTIVE` on the `CALIBRATE` notification is dropped.
- Fix: `voip-apply` waits up to 60 s for `/dev/fxs[0-9]*` and fixes its
  permissions.  Wait for the `DISCONNECT` event after `CALIBRATE` before
  requesting `ACTIVE`; use `download=0`/`skip_reset` only for diagnostics.
- Verify: `PEF32001 firmware image ... downloaded` and
  `PEF32001 calibration complete` appear, and `/dev/fxs0` is owned by
  `asterisk`.

## 10. PEF32001 ringing, hook and DTMF edge cases

- Symptom: ring continues after pickup, the line stays off-hook after a
  missed call, or a stray digit becomes a hook transition.
- Cause: an off-hook during ringing must cancel the ring work and switch
  to ACTIVE; ring cadence OFF uses DISCONNECT, while a final stop returns
  to STANDBY (or ACTIVE if the phone is off-hook).  Issuing the DTMF
  enable command inline from the event handler re-enters the outbox scan
  and can misread a stray `0x24` reply as a hook event.
- Fix: userspace calls `SET_RING(0)` on answer and hangup; the driver
  cancels ringing on off-hook.  Defer DTMF enable/disable to workqueue
  context; acknowledge system command-error events `0x0900e2xx` with
  `0x0600e000`.
- Verify: pickup stops ringing and starts audio; on-hook returns to idle;
  DTMF digits do not generate bogus hook events.

## 11. 10 ms PCM clicks

- Symptom: regular clicks in tones and speech.
- Cause: a delayed work item drifts against the PCM frame clock and
  inserts a zero-filled descriptor.
- Fix: drain the PCM descriptor ring from the PCM IRQ when available.
  When the IRQ cannot be requested, fall back to a high-resolution kthread
  (`poll_ms`, default 10 ms, capped at 20 ms).  Keep a 40 ms TX FIFO
  prefill and arm initial descriptors with silence.
- Verify: `echo dump > /proc/an758x-pcm` shows no growing underruns; a
  1 kHz tone is clean.

## 12. DTMF from short analogue bursts

- Symptom: digits are lost, especially the first one, while the phone is
  sending DTMF.
- Cause: the analogue phone emits very short DTMF bursts; `ast_dsp`
  expects two consecutive analysis blocks before reporting BEGIN.  The
  Le9641 has no hardware DTMF receiver, and the 450 Hz dial tone reflected
  into the ADC can mask the digits.
- Fix: on hardware-DTMF SLICs (PEF32001) use `FXS_CAP_DTMF_RX`; on
  Le9641 use the custom Goertzel detector over the full 20 ms frame with:
  - row/column energy threshold `1e8`
  - twist limit `6.31`
  - peak/second-peak quality `>= 4x`
  - two consecutive matching frames
- Apply the 450 Hz RX notch while dialing and clear it on the first
  detected digit.
- Verify: the log shows `FXS: DTMF custom '1'` once per key on Le9641
  (not once per frame), or hardware DTMF events on PEF32001.

## 13. First dialled digit overwritten

- Symptom: dialling `10000000000` produces `0000000000`.
- Cause: `Read(NUMBER,dial,1)` followed by `Read(NUMBER,,19)` overwrites
  the first digit.
- Fix:
  ```text
  Read(FIRST,dial,1,i,,15)
  GotoIf($["${FIRST}"=""]?congestion,1)
  Read(REST,,19,,,5)
  Set(NUMBER=${FIRST}${REST})
  ```
- Verify: the console logs the full dialled number.

## 14. DTMF after `Dial`

- Symptom: carrier progress tones or echo produce a false digit after the
  call has already been dialled.
- Cause: the custom detector kept running after digit collection.
- Fix: `collecting` is set only during collection and cleared on
  `RINGING`, `PROGRESS`, `ANSWER`, `BUSY` and `CONGESTION`.  In-call
  DTMF goes back to `ast_dsp` (or hardware DTMF when available).
- Verify: no custom digit appears after the `Dial()` line.

## 15. Sidetone is not line echo

- Symptom: the user hears their own voice in the handset, and toggling
  OSLEC makes no difference.
- Cause: this is the analogue phone's sidetone or acoustic coupling, not
  the 2-wire hybrid echo of the far-end signal.  OSLEC's reference is the
  TX signal; the user's own voice is not in that reference.
- Fix: no OSLEC change.  Test with another handset or an IVR; only a
  repeated far-end voice is line/network echo.
- Verify: `lec_enable` toggles but the sidetone remains; that is expected.

## 16. IMS P-Preferred-Identity

- Symptom: IMS accepts registration but outbound calls are rejected or
  present the wrong identity.
- Cause: `res_pjsip` only copies `P-Associated-URI` to flow (TCP/TLS)
  transports; the UDP registration needs an explicit PPI.
- Fix: add a Dial pre-dial Gosub that sets:
  ```text
  PJSIP_HEADER(add,P-Preferred-Identity)=<sip:user@domain;user=phone>
  ```
- Verify: the outbound INVITE contains PPI with the phone number and home
  domain.

## 17. HG5582A U-Boot compatibility

- Symptom: stock HG5382A recovery rejects the FIT, or an HG5382A is
  allowed to flash a voice image it cannot run.
- Cause: `compatible` and `SUPPORTED_DEVICES` serve different purposes.
- Fix:
  - DTS first compatible: `fiberhome,hg5382a`, second:
    `fiberhome,hg5582a`.
  - `SUPPORTED_DEVICES` in the image: only `fiberhome,hg5582a`.
  - preinit `05_fiberhome_board_name` restores `/tmp/sysinfo/board_name`
    to `fiberhome,hg5582a`.
- Verify: `cat /tmp/sysinfo/board_name` after boot; `sysupgrade` refuses a
  HG5382A target.

## 18. Phone LED

- Symptom: phone LED never lights or follows the wrong GPIO.
- Cause: the panel phone LED is GPIO0 active-low and is not a PON LED.
- Fix: DTS `led-phone` label `blue:phone`; `phone-led` polls
  `pjsip show registrations` for `provider-reg.*Registered`.
- Verify:
  ```sh
  cat /sys/class/leds/blue:phone/brightness
  /etc/init.d/phone-led status
  ```

## 19. UI translation collisions

- Symptom: status shows `策略路由 已连接`, or the top-level menu shows
  `Voice` instead of `语音`.
- Cause: `Present` is translated by `luci-base` as `已连接`; regenerating
  `voip.po` from only the JS files dropped the `menu.d` titles.
- Fix: use `Configured`/`Exists` for status values; keep `Voice` and
  `Configuration` in `voip.po`.
- Verify: menu shows `语音`/`配置`; status shows `策略路由 已配置`.
