# airoha-voip

Airoha AN758x VoIP stack for OpenWrt, with MaxLinear PEF32001 and
Microsemi Le9641 SLIC families.

This repository is the source tree for the VoIP packages.  The package
directories follow the OpenWrt feed layout, so the repository can also be used
directly as a feed:

```sh
echo 'src-git airoha_voip https://github.com/cc201008/airoha-voip.git;main' >> feeds.conf
./scripts/feeds update airoha_voip
./scripts/feeds install -a -p airoha_voip
```

## Packages

| Path | Package | Description |
| --- | --- | --- |
| `kernel/slic-core/` | `kmod-slic-core` | SLIC transport and device core |
| `kernel/fxs-core/` | `kmod-fxs-core`, `kmod-fxs-dummy` | FXS line core with control and PCM devices |
| `kernel/an758x-csi/` | `kmod-an758x-csi` | AN758x CSI transport interface |
| `kernel/an758x-zsi/` | `kmod-an758x-zsi` | AN758x ZSI transport interface |
| `kernel/an758x-pcm/` | `kmod-an758x-pcm` | AN758x PCM engine |
| `kernel/an758x-fxs/` | `kmod-an758x-fxs` | AN758x FXS line provider for fxs-core |
| `kernel/pef32001/` | `kmod-pef32001` | MaxLinear PEF32001 DUSLIC-XS driver |
| `kernel/le9641/` | `kmod-le9641` | Microsemi Le9641 SLIC driver |
| `net/asterisk-chan-fxs/` | `asterisk-chan-fxs` | Asterisk channel driver for fxs-core lines |
| `luci/luci-app-voip/` | `luci-app-voip`, `luci-i18n-voip-zh-cn` | LuCI VoIP configuration, `voip-apply` and `phone-led` |

## Documentation

- `docs/architecture.md` — current kernel stack, `fxs-core`/`chan_fxs` architecture and board paths
- `docs/asterisk-sip.md` — Asterisk channel, `voip-apply`, SIP/PJSIP and LuCI integration
- `docs/pitfalls.md` — symptom/cause/fix notes for the difficult bugs
- `docs/packaging.md` — feed and package layout, device profiles, seed and verification
- `docs/history.md` — reusable hardware adaptation notes for new SoCs and SLIC variants

## Credits

References:

- [airoha_voip](https://github.com/Sirherobrine23/airoha_voip) — reference for voice API integration and OSLEC; Le9641-related reference material comes from Microsemi/Microchip documentation and public sources.
- OSLEC by Steve Underwood and David Rowe.
- naoki66's ONU_CONFIG/LuCI voice page for UI inspiration.

## Supported hardware

- FiberHome HG5582A: AN7581 + Microsemi Le9641 over ZSI (`airoha/an7581`)
- XG-140G MF: AN7583 + MaxLinear PEF32001 over CSI (`airoha/an7583`);
  validated as the main debug/test target
- XG-140G MD/TF: same AN7583/PEF32001 path, but not debugged or tested

The current stack consists of `fxs-core` (line control and PCM devices) plus
the `chan_fxs` Asterisk channel driver and `luci-app-voip` configuration.

## Requirements

- OpenWrt/ImmortalWrt with the `airoha/an7581` or `airoha/an7583` target
- `telephony` and `luci` feeds for Asterisk and LuCI
- A device tree that provides the `airoha,an758x-pcm` node, the
  `airoha,an758x-zsi` or `airoha,an758x-csi` transport node, and the matching
  SLIC node (`microsemi,le9641` or `maxlinear,pef32001`)

## Thin packaging

Thin packaging is maintained by the `pon` feed and is legacy pending sync;
see `docs/packaging.md`.
