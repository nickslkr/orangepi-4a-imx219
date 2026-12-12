#!/bin/bash
# Board side of build-kernel.sh. Run with sudo.
#   list                 installed camera kernels, which one boots and which one runs
#   install KIT.tar      unpack to /lib/modules/<V> and /boot/camera-<V>; does NOT change what boots
#   switch NAME          boot /boot/camera-NAME from the next reboot
#   rollback             restore the armbianEnv.txt that was active before the last switch
#   remove NAME          delete a kernel installed by this script (not the running, selected or rollback one)
# UART rescue: in U-Boot boot another /boot/camera-* directory by hand.
set -euo pipefail
export PATH=$PATH:/usr/sbin:/sbin
ROOT=${ROOT:-}        # only for dry tests in another directory
B=$ROOT/boot; ML=$ROOT/lib/modules; ENV=$B/armbianEnv.txt; BAK=$B/armbianEnv.txt.bak_kernel
DTB=dtb/allwinner/sun55i-t527-orangepi-4a.dtb
H=$(cd "$(dirname "$0")" && pwd)
die() { echo "STOP: $*" >&2; exit 1; }
[ -n "$ROOT" ] || [ "$(id -u)" = 0 ] || die "run with sudo"
sel() { sed -n 's#^prefix=/boot/camera-\(.*\)/$#\1#p' "$1" 2>/dev/null || true; }
name() { [[ "${1:-}" =~ ^[A-Za-z0-9._+-]+$ ]] || die "give a name from: bash $0 list"; }
case "${1:-}" in
list)
    echo "running: $(uname -r) $(uname -v)"
    for d in "$B"/camera-*/; do
        n=${d%/}; n=${n##*/camera-}; f=
        [ "$n" = "$(sel "$ENV")" ] && f="$f  <- boots"
        [ "$n" = "$(sel "$BAK")" ] && f="$f  <- rollback"
        echo "  $n  ($(strings -n 20 "$d/Image" | sed -n 's/^Linux version \([^ ]*\) .*/\1/p' | head -1 || true))$f"
    done ;;
install)
    KIT=${2:-}; [ -f "$KIT" ] || KIT=$H/$KIT; [ -f "$KIT" ] || die "no such kit: ${2:-}"
    [ "$(df --output=avail -m "$B" | tail -1)" -gt 1500 ] || die "less than 1.5 GB free"
    K=$(mktemp -d "$H/unpack.XXXX"); C=; V=; T=$K/initrd
    undo() { rc=$?; rm -rf "$K"; if [ $rc != 0 ]; then echo "FAILED, nothing was switched"; [ -z "$C" ] || rm -rf "$C" "$ML/$V" "$B/config-$V"; fi; }
    trap undo EXIT
    tar -xf "$KIT" -C "$K" --no-same-owner
    ( cd "$K" && sha256sum -c --quiet SHA256SUMS ) || die "kit is damaged"
    R=$(cat "$K/kernel.release"); name "$R"
    [ ! -e "$B/camera-$R" ] && [ ! -e "$ML/$R" ] || die "$R is already installed (use remove first)"
    grep -aq "Linux version $R " "$K/Image" || die "Image is not $R"
    dtc -q -I dtb -O dts "$K/board.dtb" > "$K/board.dts"
    sed -n '/mmc@4022000 {/,/};/p' "$K/board.dts" > "$K/mmc2.txt"
    grep -q 'max-frequency = <0x3197500>' "$K/mmc2.txt" && ! grep -qE 'hs200|hs400|mmc-ddr' "$K/mmc2.txt" || die "dtb without the eMMC fix"
    grep -q 'allwinner,sunxi-cedar-ve' "$K/board.dts" && grep -q 'allwinner,bypass-mask = <0x73>' "$K/board.dts" || die "dtb is not the cedarc variant"
    if [ -e "$K/modules/$R/updates/v4l2loopback.ko" ]; then
        modinfo -F vermagic "$K/modules/$R/updates/v4l2loopback.ko" | grep -q "^$R " || die "v4l2loopback is for another kernel"
    else echo "NOTE: no v4l2loopback in this kit, the camera services need it"; fi
    V=$R; C=$B/camera-$V          # from here undo removes what we create
    mkdir -p "$ML" "$C/dtb/allwinner"
    cp -r "$K/modules/$V" "$ML/$V"; depmod -b "${ROOT:-/}" "$V"
    install -m 644 "$K/config" "$B/config-$V"
    install -m 644 "$K/Image" "$C/Image"; install -m 644 "$K/board.dtb" "$C/$DTB"
    echo "building uInitrd (about a minute)"
    mkinitramfs -o "$T" "$V"
    n=$(lsinitramfs "$T" | grep -c '\.ko' || true); [ "$n" -gt 100 ] || die "initrd has only $n modules"
    mkimage -A arm64 -O linux -T ramdisk -C gzip -n "uInitrd $V" -d "$T" "$C/uInitrd" > /dev/null
    [ "$(stat -c %s "$C/uInitrd")" -lt 60000000 ] || die "uInitrd is too large"
    cp "$K/series.bundle" "$H/series-$V.bundle"; chown --reference="$H" "$H/series-$V.bundle"
    ( cd "$C" && sha256sum Image uInitrd "$DTB" > SHA256SUMS ); echo "$V" > "$C/kernel.release"; sync
    echo "INSTALLED $V ($n initrd modules), NOT switched. Still boots: $(sel "$ENV")"
    echo "next: sudo bash $H/kernel.sh switch $V" ;;
switch)
    N=${2:-}; name "$N"; C=$B/camera-$N
    for f in Image uInitrd "$DTB"; do [ -s "$C/$f" ] || die "missing $C/$f"; done
    [ ! -f "$C/SHA256SUMS" ] || ( cd "$C" && sha256sum -c --quiet SHA256SUMS ) || die "files in $C are damaged"
    [ "$(sel "$ENV")" != "$N" ] || die "$N is already selected"
    [ -n "$(sel "$ENV")" ] || die "unexpected armbianEnv.txt"
    sed "s|^prefix=.*|prefix=/boot/camera-$N/|;s|^fdtdir=.*|fdtdir=/boot/camera-$N/dtb/allwinner|" "$ENV" > "$ENV.new"
    [ "$(grep -c "=/boot/camera-$N/" "$ENV.new")" = 2 ] || { rm -f "$ENV.new"; die "unexpected armbianEnv.txt"; }
    cp -p "$ENV" "$BAK"; chmod 644 "$ENV.new"; mv "$ENV.new" "$ENV"; sync
    diff "$BAK" "$ENV" || true
    echo "SWITCHED to $N, takes effect after reboot. Then: sudo bash imx219-selftest.sh" ;;
rollback)
    N=$(sel "$BAK"); [ -n "$N" ] || die "no switch was made by this script"
    for f in Image uInitrd "$DTB"; do [ -s "$B/camera-$N/$f" ] || die "missing $B/camera-$N/$f"; done
    cp -p "$BAK" "$ENV.new"; mv "$ENV.new" "$ENV"; sync; echo "ROLLED BACK to $N, takes effect after reboot" ;;
remove)
    N=${2:-}; name "$N"; C=$B/camera-$N
    [ "$(cat "$C/kernel.release" 2>/dev/null)" = "$N" ] || die "$N was not installed by this script"
    [ "$(uname -r)" != "$N" ] || die "$N is running"
    [ "$(sel "$ENV")" != "$N" ] && [ "$(sel "$BAK")" != "$N" ] || die "$N is selected for boot or rollback"
    rm -rf "$C" "$ML/$N" "$B/config-$N"; echo "removed $N" ;;
*) sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
esac
