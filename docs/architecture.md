# Voice architecture

This document describes the current AN758x VoIP stack.  Reusable hardware
adaptation notes are in `docs/history.md`; Asterisk and LuCI integration
are described in `docs/asterisk-sip.md`.

## Hardware paths and validation status

| Board | SoC | SLIC | Transport | Status |
| --- | --- | --- | --- | --- |
| FiberHome HG5582A | AN7581 | Microsemi Le9641 | ZSI over PCM1 | Audio/SIP bring-up validated |
| XG-140G MF | AN7583 | MaxLinear PEF32001 | CSI over PCM1 | Main debug/test target; validated |
| XG-140G MD/TF | AN7583 | MaxLinear PEF32001 | CSI over PCM1 | Not debugged or tested |

MD/TF use the same PEF32001/CSI driver path as MF, but only MF has been
exercised.  Do not describe MD/TF as validated.

The generic shared modules use the `an758x` prefix and match only the
`airoha,an758x-*` compatible family.  The EN75xx voice stack is not used on
these boards.

## Kernel layers

```text
             +---------------------------------------------+
userspace    |  asterisk-chan-fxs (chan_fxs.so)            |
             |  /dev/fxs0, /dev/fxs0-pcm, sysfs            |
             +---------------------+-----------------------+
                                   |
             +---------------------v-----------------------+
fxs          |  fxs-core: line state, event FIFO, ioctls,  |
             |  /dev/fxs*, /sys/class/fxs/fxs*             |
             +---------------------^-----------------------+
                                   |
             +---------------------+-----------------------+
slic/fxs     |  an758x-fxs provider      slic-core         |
provider     |  binds PCM to the active   transport/device |
             |  SLIC backend              registry         |
             +------+----------------------+---------------+
                    |                      |
       +------------+-----------+  +-------+------------------+
PCM    | an758x-pcm             |  | an758x-zsi or an758x-csi |
       | DMA ring, SCU clock,   |  | ZSI or CSI wrapper       |
       | OSLEC                  |  +-------+------------------+
       +------------------------+          |
                                            |
SLIC   +------------------+        +---------v---------+
       | le9641 (ZSI)     |        | pef32001 (CSI)    |
       | line profiles    |        | firmware/BBD load |
       +------------------+        +-------------------+
```

### Packages and modules

| Directory | Packages | Role |
| --- | --- | --- |
| `kernel/slic-core/` | `kmod-slic-core` | Transport registry, SLIC device registration, notifier, PCM-ready check |
| `kernel/fxs-core/` | `kmod-fxs-core`, `kmod-fxs-dummy` | Generic FXS line core and test dummy line |
| `kernel/an758x-pcm/` | `kmod-an758x-pcm` | AN758x PCM engine, slot/clock setup, DMA, OSLEC |
| `kernel/an758x-zsi/` | `kmod-an758x-zsi` | ZSI transport wrapper (`airoha,an758x-zsi`) |
| `kernel/an758x-csi/` | `kmod-an758x-csi` | CSI transport wrapper (`airoha,an758x-csi`) |
| `kernel/an758x-fxs/` | `kmod-an758x-fxs` | Creates the `fxs0` line from PCM and the registered SLIC |
| `kernel/le9641/` | `kmod-le9641` | Microsemi Le9641 backend (`microsemi,le9641`) |
| `kernel/pef32001/` | `kmod-pef32001` | MaxLinear PEF32001 DUSLIC-XS backend (`maxlinear,pef32001`) |
| `net/asterisk-chan-fxs/` | `asterisk-chan-fxs` | Asterisk channel driver `chan_fxs` |
| `luci/luci-app-voip/` | `luci-app-voip`, `luci-i18n-voip-zh-cn` | LuCI pages, `voip-apply`, `phone-led` |

`an758x-zsi` and `an758x-csi` are transport-only.  PCM clock/slot setup
lives in `an758x-pcm`; the SLIC drivers wait for `slic_pcm_ready()` before
probing.  `an758x-fxs` registers a notifier with `slic-core`; when a SLIC
device appears, it creates an `fxs-core` line backed by the AN758x PCM
operations.

The installed `modules.d` entries cover `an758x-csi` or `an758x-zsi`,
`an758x-fxs`, and the board's SLIC driver (`le9641` or `pef32001`);
module dependencies bring in `slic-core`, `fxs-core` and `an758x-pcm`.

### Device tree nodes

The drivers match these compatibles and phandles:

- PCM node: `airoha,an758x-pcm`, optionally `airoha,chip-scu` and
  `airoha,scu-hir`.
- ZSI node: `airoha,an758x-zsi`, with optional `airoha,scu` and
  `airoha,chip-scu` (consumed by Le9641 through `airoha,zsi`).
- CSI node: `airoha,an758x-csi`, with `csi` memory resource and optional
  `airoha,scu` / `airoha,chip-scu`.
- Le9641 node: `microsemi,le9641`, `airoha,zsi` phandle, optional
  `airoha,bus-slots` (default 4) and `airoha,no-zsi-tx-shift`.
- PEF32001 node: `maxlinear,pef32001`, `airoha,csi` phandle, optional
  `reset-gpios`, `reset-interval-ms`, `int-gpios`,
  `maxlinear,int-pull-bit`, and `airoha,bus-slots` (default 4).

## AN7581 + Le9641 over ZSI (HG5582A)

- `an758x-zsi` runs the full SCU/wrapper sequence by default
  (`init_mode=0`).  It sets NP SCU interface mode 5, clocks/pinmux, writes
  the ZSI CFG/EN values, and pulses only the ZSI reset bit
  (`0x1fb00834` bit 4).  PCM block reset bits must not be pulsed.
- `an758x-pcm` owns the PCM clock gate and slot table.  Channel 0 uses
  bus slot 4; the single active slot writes `0x10301020` to TX/RX slot 0.
- `le9641` detects RCN/PCN `08 49`, loads device, DC, AC and ring line
  profiles, and uses the 90 V IB profile with the ZSI clock slot set for
  this board.  Initialisation leaves the switcher in low-power mode
  (`SWCTRL=0x05`), clears `CALCTRL`, then enters active+codec
  (`STATE=0x23`).  The codec is linear 16-bit.
- The default ZSI TX shift puts the SLIC on TX slot 3 and RX slot 4;
  `airoha,no-zsi-tx-shift` disables that shift.
- Hook detection polls `SIGREG` on a delayed work item: 50 ms normally,
  250 ms while off-hook, with 3-sample debounce.  Polling is skipped while
  ring voltage is active because it corrupts the hook bit.
- Le9641 has no hardware DTMF events; DTMF is detected in software by
  `chan_fxs` (see `docs/asterisk-sip.md`).

## AN7583 + PEF32001 over CSI (XG-140G MF)

- `an758x-csi` uses the same PCM-SPI wrapper in CSI mode.  It configures
  the CSI clock-source bits without disturbing the PCM clock bit in the
  same SCU register, sets pinmux, pulses only the CSI reset bit, and
  re-runs the wrapper configuration before every transaction.
- Every register read drains a complete 10-byte CSI frame (the first byte
  is the interface latency byte).  Polling uses a 2 us wait and a 10 us
  inter-byte gap as required by the interface.  Frames run with local
  IRQs disabled so an interrupt cannot leave the shared bus mid-frame and
  cause audible glitches.
- The PEF32001 reset sequence uses a high-low-high pulse on `reset-gpios`
  (active-low).  CSI is enabled while the chip is held in reset, then
  reset is released.  The CSI wrapper bring-up is repeated here because
  PCM is already running when the SLIC driver probes.
- After reset the driver performs the chip host-interface sequence, waits
  for `BINF`, loads the DUSLIC-XS firmware image, verifies the version,
  switches `HOST_CFG` from download/SPI mode (`0x84`) to command mode
  (`0x0006`), loads `DXS_BBD_IBB12.bin` from `/lib/firmware`, and runs
  line calibration.  Firmware downloads by default; `download=0` keeps a
  running application image.
- On MF the PEF32001 INT output is GPIO5, active-low, with the chip SCU
  pull-up enabled.  The driver requests a falling-edge threaded IRQ and
  drains the CSI mailbox in process context.  If no INT GPIO/IRQ is
  available (TF/MD), it falls back to the 10 ms polling thread
  (`hook_tick_ms`).
- PEF32001 reports hook and DTMF events through the mailbox and has the
  `FXS_CAP_DTMF_RX` capability; `chan_fxs` then uses hardware digits
  instead of the in-band detector.
- PCM configuration uses interface payload `0x87010000` and channel
  payload `0x80000304` (TX slot 3, RX slot 4) for the PEF32001 path.

## fxs-core userspace interface

A line registered by `an758x-fxs` creates:

- `/dev/fxs0`: control device.  Single-open; a second open returns
  `EBUSY`.  `read()` returns `struct fxs_event` records (`HOOK`, `RING`,
  `DTMF`, `FAULT`); `poll()` reports readable events.  Closing resets
  ring/active state and returns the line to idle.
- `/dev/fxs0-pcm`: PCM device.  8 kHz, signed 16-bit linear, mono,
  160-byte (10 ms) frames.  Single-open.  Opening starts the PCM stream;
  closing stops it.  `read()`, `write()` and `poll()` map to the AN758x
  PCM engine.
- `/sys/class/fxs/fxs0/`:
  - `line_name` (ro): configured line name, default `line1`.
  - `state` (ro): `idle`, `ringing`, `active`, `fault`.
  - `hook` (ro): `onhook`, `offhook`, or `unknown`.
  - `ringing`, `active` (ro): `0` or `1`.
  - `ring_cadence` (rw): comma-separated `on_ms,off_ms` pairs, up to 4
    components, each value 50..10000 ms.  Default is `1000,4000`.
    `voip-apply` writes the country cadence here.

The device nodes are created mode `0600`; `voip-apply` waits for them and
changes ownership to `asterisk:asterisk` mode `0660` (or `0666` when the
asterisk user does not exist).

### Control ioctls

Defined in `include/fxs.h`, magic `'F'`:

```c
struct fxs_caps { ... };
struct fxs_status { state, hook, ringing, active, ... };
struct fxs_ring_component { __u32 on_ms; __u32 off_ms; };
struct fxs_ring_cadence { __u32 version; __u32 components;
                          struct fxs_ring_component component[4]; };
struct fxs_event { __u32 type; __u32 value; __u32 flags; __u32 reserved; };

FXS_IOC_GET_CAPS        _IOR('F', 0x00, struct fxs_caps)
FXS_IOC_GET_STATUS      _IOR('F', 0x01, struct fxs_status)
FXS_IOC_SET_RING        _IOW('F', 0x02, int)
FXS_IOC_SET_ACTIVE      _IOW('F', 0x03, int)
FXS_IOC_GET_HOOK        _IOR('F', 0x04, int)
FXS_IOC_GET_EVENT       _IOR('F', 0x06, struct fxs_event)
FXS_IOC_CLAIM           _IOW('F', 0x07, int)
FXS_IOC_RELEASE         _IO('F', 0x08)
FXS_IOC_GET_LINE_NAME   _IOR('F', 0x09, char[FXS_LINE_NAME_MAX])
FXS_IOC_SET_ECHO_CANCEL _IOW('F', 0x0a, int)
FXS_IOC_SET_RING_CADENCE _IOW('F', 0x0b, struct fxs_ring_cadence)
```

Only the control device accepts the mutating/ownership ioctls; the PCM
device accepts the read-only queries and returns `ENOTTY` for the rest.
`FXS_IOC_SET_RING_CADENCE` and `FXS_IOC_SET_ECHO_CANCEL` configure the
active backend; `FXS_CAP_GAIN`, `FXS_CAP_DTMF_RX`, etc. are reported by
`GET_CAPS`.  `CLAIM`/`RELEASE` provide advisory ownership between
non-root users.

## Debug interfaces

- `/proc/an758x-pcm`: reading returns the last RX frame.  Writing accepts
  `clock`, `start`, `stop`, `loopback`, `test`, `tone`, `toneloop`,
  `dump`, `ec`, `ecreset`, `rx`, `rxreset`.
- `/proc/le9641`: reading dumps ID/state/OPFUNC/slots/hook.  Writing
  accepts `detect`, `init`, `audio`, `onhook`, `offhook`, `ring`,
  `ringstop`, `hook`, `dump`.
- `/proc/an758x-zsi`: writing accepts `id`, `dump`, `r <ec> <reg> <len>`,
  `w <ec> <reg> <byte>...` (hex arguments).
- PEF32001 has no proc interface; use dmesg and its module parameters.

Selected module parameters:

- `an758x-pcm`: `use_irq` (default on), `poll_ms` (10 ms fallback poll,
  capped at 20), `char_loopback`, `lec_enable` (0664), `lec_taps`,
  `lec_adaption_mode`.
- `an758x-zsi`: `init_mode` (0 full bring-up), `gap_us`.
- `an758x-fxs`: `line_name`.
- `le9641`: `feed_ila`.
- `pef32001`: `use_slic_irq`, `int_gpio`, `int_pull_bit`,
  `reset_interval_ms`, `skip_reset`, `hook_tick_ms`, `calibrate`,
  `download`, `fw_image`, `bbd_name`.

## Userspace flow

`voip-apply` turns `/etc/config/voip` into network/firewall state and
`/etc/asterisk/{pjsip,extensions,fxs}.conf`; `chan_fxs` opens
`/dev/fxs0` and `/dev/fxs0-pcm`.  See `docs/asterisk-sip.md` for the
Asterisk channel, SIP generation and LuCI behavior.
