# VoIP packaging and feed split

## Repository layout

`airoha-voip` is a feed-compatible source repository.  Do not put a
top-level `package/` directory in it; OpenWrt feed scanning expects package
directories directly below the repository root:

```text
kernel/slic-core/
kernel/fxs-core/
kernel/an7581-csi/
kernel/an7581-zsi/
kernel/an7581-pcm/
kernel/an7581-fxs/
kernel/pef32001/
kernel/le9641/
net/asterisk-chan-fxs/
luci/luci-app-voip/
```

Every kernel package has one `Makefile`, one static `Kbuild` and its sources
under `src/`.  `src/` never contains a Makefile.

## Thin packages in openwrt-pon-feed

`openwrt-pon-feed` carries only Makefiles.  The shared source pin lives in
`airoha-voip.mk`:

```text
PKG_SOURCE_PROTO:=git
PKG_SOURCE_URL:=https://github.com/yveming/airoha-voip.git
PKG_SOURCE_VERSION:=<full commit>
PKG_SOURCE_DATE:=YYYY-MM-DD
PKG_SOURCE_SUBDIR:=airoha-voip-XG-140G-TF
PKG_SOURCE:=airoha-voip-XG-140G-TF.tar.zst
PKG_MIRROR_HASH:=skip
```

All voice thin Makefiles include this file and extract only their own package
subdirectory.  Changing the source pin is a one-line change in
`airoha-voip.mk`.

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

The XG-140G MD/TF profiles use the PEF32001 path; HG5582A uses the Le9641
path.  The common voice packages are selected through the `airoha-voip` meta
package, and each profile adds its own transport and SLIC package.

## Required VoIP packages

The device profile and seed must provide the runtime set, either directly
or through the `airoha-voip` meta package:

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
kmod-an7581-pcm
kmod-an7581-fxs
kmod-fxs-core
luci-app-voip
luci-i18n-voip-zh-cn
```

The SLIC and transport packages are added per device:

```text
# XG-140G MD/TF
kmod-an7581-csi
kmod-pef32001

# HG5582A
kmod-an7581-zsi
kmod-le9641
```

`asterisk-pjsip` and `asterisk-res-pjproject` are pulled by
`luci-app-voip`, so they may not appear in the seed/profile even though
they are installed.

## Verification

Check the per-device APK database, not only the seed:

```sh
T=build_dir/target-aarch64_cortex-a53_musl/linux-airoha_an7581/target-dir-*
grep -E '^P:(asterisk|kmod-slic-core|kmod-an7581|kmod-pef32001|kmod-le9641|luci-app-voip|luci-i18n-voip)' \
  "$T/lib/apk/db/installed"
```

On a running device:

```sh
for p in asterisk asterisk-chan-fxs asterisk-pjsip \
  kmod-slic-core kmod-an7581-pcm kmod-an7581-fxs kmod-fxs-core \
  luci-app-voip luci-i18n-voip-zh-cn
do
  apk info -e "$p" >/dev/null 2>&1 || echo "MISS $p"
done
```
