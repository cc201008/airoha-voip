# VoIP packaging and feed split

## Repository layout

This repository is the authoritative package source.  The section on `pon`
feed thin packages below is legacy and pending sync with the current feed
layout; do not treat it as a description of the present feed structure.

`airoha-voip` is a feed-compatible source repository.  Do not put a
top-level `package/` directory in it; OpenWrt feed scanning expects package
directories directly below the repository root:

```text
kernel/slic-core/
kernel/fxs-core/
kernel/an758x-csi/
kernel/an758x-zsi/
kernel/an758x-pcm/
kernel/an758x-fxs/
kernel/pef32001/
kernel/le9641/
net/asterisk-chan-fxs/
luci/luci-app-voip/
```

Every kernel package has one `Makefile`, one static `Kbuild` and its sources
under `src/`.  `src/` never contains a Makefile.

## Thin packages in the pon feed (legacy, pending sync)

> **Legacy pending sync:** this section records the older thin-package
> scheme and is not yet updated to the current pon feed structure.  Verify
> against the pon feed before relying on it.

The older scheme had the pon feed carry only Makefiles, with the shared
source pin and archive/directory naming maintained by the pon feed:

```text
PKG_SOURCE_PROTO:=git
PKG_SOURCE_URL:=https://github.com/cc201008/airoha-voip.git
PKG_SOURCE_VERSION:=<full commit>
PKG_SOURCE_DATE:=YYYY-MM-DD
PKG_MIRROR_HASH:=skip
```

Source pin fields, archive names, directory names and extraction paths are
maintained by the pon feed; do not duplicate them in this repository.

## Device profile

The HG5582A image uses one profile without a `voice` suffix:

```text
Device/fiberhome_hg5582a
```

- `DEVICE_DTS := an7581-fiberhome-hg5582a`
- `SUPPORTED_DEVICES += fiberhome,hg5582a`
- no `DEVICE_VARIANT`; the image is
  `...-fiberhome_hg5582a-squashfs-sysupgrade.itb`
- DTS keeps `fiberhome,hg5382a` as the first compatible string for the
  stock HG5382A U-Boot
- `05_fiberhome_board_name` restores the real board name

The XG-140G MF/MD/TF profiles use the PEF32001 path; HG5582A uses the
Le9641 path.  Only XG-140G MF has been debugged and validated; MD/TF are
untested.  Each profile lists its transport and SLIC package explicitly.

## Required VoIP packages

The device profile and seed must provide the runtime set:

```text
asterisk
asterisk-chan-fxs
asterisk-pjsip
asterisk-res-pjproject
asterisk-app-playtones
asterisk-app-read
asterisk-app-waituntil
asterisk-app-senddtmf
asterisk-app-stack
asterisk-app-verbose
asterisk-func-volume
asterisk-codec-alaw
asterisk-codec-ulaw
asterisk-codec-g722
asterisk-format-wav
asterisk-res-agi
asterisk-res-musiconhold
asterisk-res-rtp-asterisk
asterisk-res-speech
asterisk-sounds
kmod-slic-core
kmod-an758x-pcm
kmod-an758x-fxs
kmod-fxs-core
luci-app-voip
luci-i18n-voip-zh-cn
```

The SLIC and transport packages are added per device:

```text
# XG-140G MF (validated); MD/TF use the same packages but are untested
kmod-an758x-csi
kmod-pef32001

# HG5582A
kmod-an758x-zsi
kmod-le9641
```

`asterisk-pjsip` and `asterisk-res-pjproject` are pulled by
`luci-app-voip`, so they may not appear in the seed/profile even though
they are installed.

## Verification

Check the per-device APK database, not only the seed.  Use the target
directory for the board being tested (`linux-airoha_an7581` for HG5582A,
`linux-airoha_an7583` for XG-140G):

```sh
T=build_dir/target-aarch64_cortex-a53_musl/linux-airoha_an7581/target-dir-*
grep -E '^P:(asterisk|kmod-slic-core|kmod-an758x|kmod-pef32001|kmod-le9641|luci-app-voip|luci-i18n-voip)' \
  "$T/lib/apk/db/installed"
```

On a running device:

```sh
for p in asterisk asterisk-chan-fxs asterisk-pjsip \
  kmod-slic-core kmod-an758x-pcm kmod-an758x-fxs kmod-fxs-core \
  luci-app-voip luci-i18n-voip-zh-cn
do
  apk info -e "$p" >/dev/null 2>&1 || echo "MISS $p"
done
```
