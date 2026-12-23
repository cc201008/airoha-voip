# Asterisk channel, SIP and LuCI

This document describes the current userspace integration on top of the
kernel stack in `docs/architecture.md`.

## Asterisk channel driver

`asterisk-chan-fxs` installs `/usr/lib/asterisk/modules/chan_fxs.so` and
the sample `/etc/asterisk/fxs.conf`.  The module registers the Asterisk
channel technology `FXS`; a line is addressed as `FXS/<line_name>`, for
example `Dial(FXS/line1,60)`.

It opens the `fxs-core` control and PCM devices and keeps the PCM file
descriptor in Asterisk's channel polling loop (no private audio thread):

- audio: `/dev/fxs0-pcm`, 8 kHz signed linear 16-bit mono, 10 ms frames;
- control/events: `/dev/fxs0`, hook/ring/DTMF events and ioctls.

### `/etc/asterisk/fxs.conf`

`voip-apply` regenerates the file from `/etc/config/voip`.  Keys in
`[general]`:

```ini
line = 0
ctl_dev = /dev/fxs0
pcm_dev = /dev/fxs0-pcm
context = from-analog
exten = s
line_name = line1
tx_gain = 0          # dB, -14..+6, applied to audio sent to the network
rx_gain = 0          # dB, -14..+6, applied to audio received from the network
echo_cancellation = 1
dialtone_notch = 450 # Q=3 biquad notch applied to RX while dialling
```

Changing `line_name` or gains takes effect after an Asterisk reload/
restart.  `echo_cancellation` is applied to the PCM engine through
`FXS_IOC_SET_ECHO_CANCEL` when the module loads.

### DTMF and gain behavior

- Le9641 has no hardware DTMF events.  During digit collection `chan_fxs`
  runs a custom Goertzel detector on each 20 ms-equivalent batch
  (threshold `1e8`, twist limit `6.31`, peak/second-peak ratio >= 4, two
  matching frames) so short analogue bursts are not lost.  The detector
  is active only while `collecting` is set; once the call progresses
  (`RINGING`, `PROGRESS`, `ANSWER`, `BUSY`, `CONGESTION`) detection falls
  back to `ast_dsp`.
- A 450 Hz dial-tone notch is applied to RX while `dialing` is set,
  because the 2-wire hybrid reflects dial tone strongly enough to mask
  DTMF.  `dialing` clears on the first detected digit end.
- PEF32001 reports digits as hardware events (`FXS_CAP_DTMF_RX`), so the
  in-band detector is disabled for that backend.
- `chan_fxs` logs confirmed custom digits at verbose level 3 as
  `FXS: DTMF custom '<digit>'`.
- SIP-to-FXS DTMF is generated as in-band audio by Asterisk's tone code;
  the SLIC has no out-of-band DTMF path.  `chan_fxs` advertises G.711
  A-law/u-law, G.722 and signed linear.
- OSLEC (GPL-2.0, 128 taps = 16 ms by default) is compiled into
  `an758x-pcm.ko`.  It pairs each RX descriptor with the exact TX frame
  sent in that descriptor slot.  It removes line echo reflected by the
  2-wire hybrid, not the handset's sidetone or acoustic coupling.

## `voip-apply` and `/etc/config/voip`

`/usr/libexec/voip-apply` is the single backend.  Commands:

```sh
/usr/libexec/voip-apply boot     # early boot: network/firewall + config, no service start
/usr/libexec/voip-apply apply    # apply config, reload/start Asterisk as configured
/usr/libexec/voip-apply reload   # alias of apply
/usr/libexec/voip-apply hotplug up|down
/usr/libexec/voip-apply restart  # regenerate and restart Asterisk
/usr/libexec/voip-apply status   # key=value runtime summary for LuCI
```

`/etc/config/voip` is the only schema; legacy `/etc/config/voice` and
`/etc/config/onu-voice` files are not migrated.  The package installs
`/etc/config/voip` from `/usr/share/voip/voip.default`, which is the only
maintained default.  If the file is missing, `voip-apply` restores it from
the template.  An existing file is not checked for missing fields or other
damage; a damaged configuration is left for LuCI/UCI or the user to fix.
Sections:

- `config voip 'config'`: service switch, protocol (`sip` / `ims_sip`),
  test mode, line name, country, timers, gain/echo/jitter options.
- `config network 'network'`: voice VLAN link settings.
- `config sip 'sip'`: proxy/registrar/outbound/standby servers,
  transports, DSCP, registration timers, heartbeat and credentials.
- `config digitmap 'digitmap'`: dial-plan patterns and timers.
- `config codec '...'`: codec list with priority.

### Voice network

- Only `route` mode is implemented.  The VLAN has **no default**; an
  enabled voice network with an empty/invalid VLAN is rejected.
- Defaults: `uplink=pon0`, device `name=voip`, logical interface
  `interface=voip`, `ip4table=101`, proto `dhcp`, MTU `1460`, 802.1p
  priority `6`.
- It creates:
  - `network.voip_vlan`: 8021q device on the uplink with the
    configured name/VLAN (and optional MAC).
  - `network.<interface>` with `device=<name>`, `proto=dhcp|static`,
    `ip4table=<table>`, `voip=1`, metric 2100.
  - `firewall.voip_zone` (input/forward DROP) and rules allowing
    SIP UDP/TCP 5060 and RTP UDP 10000-20000 on the voice interface.
- Existing managed devices are recognized by the section-name suffix
  `voip_vlan`, regardless of prefix, so old `network.luci_voip_vlan`
  sections are cleaned up and replaced.  The old `luci_voip=1` interface
  marker and `firewall.luci_voip_*` sections are also removed when the
  configuration is applied.
- `defaultroute` is not set, so netifd installs the default route into the
  voice policy table only.  netifd generates the policy rules for
  `ip4table`; `voip-apply` does not add a manual `ip rule`.
- If a legacy non-managed `network.voip` uses the same uplink VLAN, it is
  removed and its MAC is copied into `voip.network.macaddr` when none is
  set.  VLAN conflicts with other 8021q devices, IPTV service VLANs and
  the multicast VLAN are rejected.
- MTU and egress QoS map are applied with `ip link set`; the device name
  can be renamed and the old managed interface section is removed.
- The interface hotplug script calls `voip-apply hotplug` for the
  configured interface.

### SIP / PJSIP generation

`/etc/asterisk/pjsip.conf` is generated from the `sip` section:

- Transports are emitted as needed (`transport-udp`, optionally `tcp`/
  `tls`).  The bind address is the voice interface's IPv4 address when
  available (or the configured static address), otherwise `0.0.0.0:5060`;
  TLS uses 5061 and requires `/etc/asterisk/keys/asterisk.pem`, otherwise
  it falls back to UDP with a log warning.
- A provider config (auth, AOR, endpoint, registration, identify) is
  generated when the service is enabled and a SIP user plus registrar/
  proxy are configured.  There is no separate "register" toggle:
  configuring SIP always emits `[provider-reg]`.
- Proxy/registrar/outbound hosts and ports map to endpoint/AOR,
  registration and `outbound_proxy`.  The primary server is used;
  `standby_*` fields are stored but not used by the generator.
- Codecs are sorted by priority and emitted as `allow=` lines (G.729 is
  included only if `codec_g729.so` exists).  `dtmf_method` maps to
  `dtmf_mode` (`rfc4733`, `info`, `inband`, `auto`); the stored payload
  type is informational because PJSIP negotiates telephone-event from SDP.
- Registration period/retry map to `expiration`, `retry_interval`,
  `forbidden_retry_interval`.  Session timers clamp the minimum to 90 s.
  Signalling/media DSCP map to `tos`/`tos_audio`; active heartbeat maps to
  `qualify_frequency`/`qualify_timeout`.
- For `ims_sip`, `user_eq_phone=yes` is emitted and the dial plan adds
  `P-Preferred-Identity: <sip:user@domain;user=phone>` from the phone
  number (or the user part of `auth_username`).  This is needed because
  `res_pjsip` only copies `P-Associated-URI` onto flow transports
  (TCP/TLS), not the UDP registration.
- If the effective bind address changes, Asterisk is restarted because
  `res_pjsip` cannot reliably rebind an existing transport socket;
  otherwise only dialplan/PJSIP modules are reloaded.  An unchanged
  startup does not revive Asterisk if the voice service is disabled.

### Dial plan and FXS service

`/etc/asterisk/extensions.conf` is generated with `[from-analog]`,
`[from-sip]` and `[voice-pre]`:

- `test_mode=echo`: answer and `Echo()`.
- `test_mode=sip_read`: answer, `Read(NUMBER,,20,,,10)`, then dial
  `PJSIP/${NUMBER}@provider`.
- `test_mode=sip_fixed`: dial the configured `fixed_number`.
- `test_mode=sip_digitmap`: collect the first digit with `Read(FIRST,...)`
  then the rest, so the first digit is not overwritten; the generated
  extension patterns from `digit_map` are dialled when enabled, otherwise
  `_X.` is accepted.  Invalid/empty dial plan falls through to congestion.
- `Dial()` uses the `g` option and a pre-dial subroutine when jitter
  buffer or IMS PPI is active; the `JITTERBUFFER(fixed)` depth is taken
  from `voip.config.jitter_buffer_ms`.
- Post-dial logic plays busy tone when the call was not answered and no
  early media was received; `FXS_EARLY_MEDIA`/`FXS_ANSWERED` variables are
  set by `chan_fxs`.
- `[from-sip]` dials `FXS/<line_name>` with `no_answer_timer` when
  `inbound=1`; otherwise inbound extensions hang up.
- `voip.config.enabled` also drives `/etc/config/asterisk`
  `general.enabled` and `general.interface`; disabling the voice service
  stops and disables the Asterisk init script.

Other `voip-apply` actions:

- Sets `indications.conf` country to `voip.config.country`.
- Writes country ring cadence to `/sys/class/fxs/fxs*/ring_cadence`:
  `cn`/default `1000,4000`, `us` `2000,4000`, `uk`
  `400,200,400,2000`.
- Waits up to 60 s for `/dev/fxs*` and fixes device ownership/permissions
  so Asterisk running as user `asterisk` can open them after PEF firmware
  download.
- `/etc/init.d/voip` runs `voip-apply boot` at `START=18`; reload triggers
  on the `voip` uci config.

## LuCI pages

The menu is **Services -> Voice** with two views:

- **Status** (`voip/status`): calls `voip-apply status` and renders cards
  for **Voice network**, **Voice service**, **SIP / PJSIP** and **FXS
  line** (network state/IP/route, protocol/test mode/Asterisk/calls,
  SIP registration/endpoint/detail, `/dev/fxs0`/PCM/terminal/hook/state).
  Buttons: **Restart Asterisk** and **Refresh**.  Save/Reset footer hooks
  are disabled (`handleSaveApply: null`, `handleSave: null`,
  `handleReset: null`).
- **Configuration** (`voip/config`): a tabbed form with top-level tabs
  **Voice network**, **Voice service**, **SIP**, **Digit map**, **Codecs**.
  The SIP tab and its menu item are hidden unless the protocol is
  `sip`/`ims_sip`.  The SIP page is flat; authentication fields
  (`auth_username`, `auth_password`, `phone_number`) are at the end.
  There is no registration toggle.  The codec table is sorted by priority
  and has no per-port column.

Notable form fields and values:

- Voice network: enable, uplink, device/interface names, VLAN ID
  (1..4094), 802.1p priority, MAC, MTU, DHCP/static IP settings, policy
  table (1..252).  Enable defaults off; VLAN has no default.
- Voice service: enable, test mode, fixed destination, line name,
  country/ring cadence, timers, inbound switch, protocol (`sip` /
  `ims_sip`), DTMF mode, CLIP, flash-hook range, codec negotiation rule,
  fax mode/negotiation, time sync, TX/RX gain, echo cancellation, jitter
  buffer.
- SIP: proxy, registrar, outbound proxy, standby servers, DSCP,
  registration/session timers, heartbeat, and at the end authentication
  user/password/phone number.  Only the primary servers are emitted by
  `voip-apply`.
- Digit map: enable, matching mode, timers, and `|`-separated patterns.
- Codecs: add/remove rows with codec, packetization (10/20/30 ms) and
  priority (lower first).

Menu titles `Voice` and `Configuration` are kept in `voip.po` so the
Chinese menu stays translated; status uses non-colliding labels such as
`Configured`/`Exists` instead of `Present`.

## Phone LED

The HG5582A/HG5382A panel phone LED is the active-low `blue:phone` GPIO.
`/etc/init.d/phone-led` runs `/usr/libexec/phone-led`, which polls:

```sh
asterisk -rx 'pjsip show registrations'
```

and writes `1`/`0` to `/sys/class/leds/blue:phone/brightness` depending
on whether `provider-reg` is `Registered`.  It does not depend on a WAN
interface name.  `99-phone-led` enables and restarts the service on first
boot.

## Common checks

```sh
asterisk -rx 'module show like chan_fxs'
asterisk -rx 'pjsip show transports'
asterisk -rx 'pjsip show registrations'
asterisk -rx 'dialplan show from-analog'
/usr/libexec/voip-apply status
cat /sys/class/fxs/fxs0/{state,hook,ring_cadence}
ls -l /dev/fxs0 /dev/fxs0-pcm
```

Logs: `logread`, `dmesg`, and Asterisk console (`asterisk -rvvv`).

## Current limitations

- Single FXS port; `chan_fxs` owns one line (`line = 0`).
- Audio is 8 kHz narrowband.
- Le9641 loads line profiles directly; the full codec calibration
  sequence is not implemented.
- SIP-to-FXS DTMF is in-band audio only.
- H.248 is not part of this stack.
- Standby SIP servers are stored in config but not used by the generator.
- On XG-140G, only MF is validated; MD/TF are untested.
