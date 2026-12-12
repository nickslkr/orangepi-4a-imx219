#!/bin/bash
# PC (Linux or WSL): move the patch series to a 7.3.x stable tag, build it and pack a kit for the board.
#
#   bash build-kernel.sh [--prepare-only] [VERSION] [SUFFIX]
#     First run: the kernel repository is created in $REPO (default ~/opi4a-linux-7.3) from
#     kernel/series-v7.3.8.bundle and kernel.org.
#     LOOPBACK=DIR   v4l2loopback source with the patches from v4l2loopback/; it goes into the kit.
#                    LOOPBACK=none builds a kit without it.
#     VERSION  e.g. 7.3.9; default = newest 7.3.x on kernel.org
#     SUFFIX   kernel name suffix, default "+"  ->  7.3.9+   (second build of one version: +2, +3 ...)
#
# The series is taken from the newest local branch opi4a-7.3.N (based on tag v7.3.N).
# If a patch conflicts, the script stops and names it. Fix it in the worktree, run
# "git rebase --continue" there, then start this script again with the same arguments.
# Nothing is installed or sent to the board. The old branch and tree stay untouched.
set -Eeuo pipefail
trap 'echo "STOP: unexpected error at line $LINENO: $BASH_COMMAND" >&2' ERR
SERIES=7.3
R=${REPO:-$HOME/opi4a-linux-7.3}
OUT=${KITS:-$HOME/opi4a-kits}
URL=https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git
TOP=$(dirname "$(dirname "$(readlink -f "$0")")")
LOOPBACK=${LOOPBACK:-}
DTS=sun55i-t527-orangepi-4a-cedarc
# must not change silently between versions
CRIT="VIDEO_SUNXI_CEDAR_VE VIDEO_SUN6I_CSI VIDEO_SUN6I_MIPI_CSI2 VIDEO_IMX219 PHY_SUN6I_MIPI_DPHY
 PHY_SUN55I_A523_MIPI_DPHY SUN50I_IOMMU DMABUF_HEAPS DMABUF_HEAPS_SYSTEM DMABUF_HEAPS_CMA CMA_SIZE_MBYTES
 DRM_PANFROST MMC_SUNXI EXT4_FS STMMAC_ETH MAXIO_PHY BRCMFMAC USB_ACM USB_SERIAL_CH341"
MODS="sunxi-ve imx219 sun6i-mipi-csi2 phy-sun55i-a523-mipi-dphy panfrost brcmfmac cdc-acm ch341"

say() { printf '\n== %s\n' "$*"; }
die() { printf '\nSTOP: %s\n' "$*" >&2; exit 1; }

PREP=; [ "${1:-}" = --prepare-only ] && { PREP=1; shift; }
VER=${1:-}; SUF=${2:-+}
[ "$LOOPBACK" = none ] || [ -n "$PREP" ] || [ -f "$LOOPBACK/v4l2loopback.c" ] || die "set LOOPBACK=DIR (patched v4l2loopback source) or LOOPBACK=none"
if ! git -C "$R" rev-parse --git-dir >/dev/null 2>&1; then
    [ ! -e "$R" ] || die "$R exists but is not a git repository"
    say "creating $R (downloads the kernel source once)"
    git init -q --bare "$R"
    git -C "$R" fetch --depth 1 --no-tags "$URL" refs/tags/v7.3.8:refs/tags/v7.3.8 || { rm -rf "$R"; die "could not fetch v7.3.8"; }
    git -C "$R" fetch -q "$TOP/kernel/series-v7.3.8.bundle" opi4a-7.3.8:opi4a-7.3.8 || { rm -rf "$R"; die "could not read the series bundle"; }
fi
if [ -z "$VER" ]; then
    VER=$(git ls-remote --tags "$URL" "v$SERIES.*" | sed -n "s#.*refs/tags/v\($SERIES\.[0-9]*\)\$#\1#p" | sort -V | tail -1)
    [ -n "$VER" ] || die "could not get the tag list from kernel.org"
    say "newest stable: $VER"
fi
[[ $VER =~ ^${SERIES//./\\.}\.[0-9]+$ ]] || die "VERSION must look like $SERIES.9 (other series need a manual port)"
[[ $SUF =~ ^\+[0-9]*$ ]] || die "SUFFIX must be + or +2, +3 ..."
TAG=v$VER; BR=opi4a-$VER; V=$VER$SUF; T=${R%/*}/opi4a-linux-$VER

# ---- 1. tree with our series on top of $TAG
if ! git -C "$R" rev-parse -q --verify "refs/tags/$TAG" >/dev/null; then
    say "fetching $TAG"
    git -C "$R" fetch --depth 1 --no-tags "$URL" "refs/tags/$TAG:refs/tags/$TAG" || die "could not fetch $TAG (not released yet, or no network)"
fi
if git -C "$R" rev-parse -q --verify "refs/heads/$BR" >/dev/null || [ -e "$T" ]; then
    [ -e "$T/.git" ] || { [ ! -e "$T" ] || die "$T exists but is not a git tree"; git -C "$R" worktree prune; git -C "$R" worktree add -q "$T" "$BR"; }
    G=$(git -C "$T" rev-parse --absolute-git-dir)
    [ ! -d "$G/rebase-merge" ] && [ ! -d "$G/rebase-apply" ] ||
        die "a rebase is not finished in $T: fix the files, git add, git rebase --continue (or --abort), then run me again"
    say "using the existing tree $T"
else
    OLD=$(git -C "$R" for-each-ref --format='%(refname:short)' "refs/heads/opi4a-$SERIES.*" | grep -E "^opi4a-$SERIES\.[0-9]+\$" | sort -V | tail -1) || true
    [ -n "$OLD" ] || die "no source branch opi4a-$SERIES.N in $R"
    OLDTAG=v${OLD#opi4a-}
    git -C "$R" merge-base --is-ancestor "$OLDTAG" "$OLD" || die "$OLD is not based on $OLDTAG"
    N=$(git -C "$R" rev-list --count "$OLDTAG..$OLD")
    say "moving $N commits: $OLD -> $BR"
    git -C "$R" worktree add -q -b "$BR" "$T" "$OLD"
    if ! git -C "$T" rebase --onto "$TAG" "$OLDTAG" "$BR" > "$T.rebase.log" 2>&1; then
        tail -5 "$T.rebase.log"
        echo; echo "patch:     $(git -C "$T" log -1 --format='%h %s' REBASE_HEAD 2>/dev/null || echo '?')"
        echo "conflicts:"; git -C "$T" diff --name-only --diff-filter=U | sed 's/^/   /'
        echo "undo all:  git -C $T rebase --abort; git -C $R worktree remove --force $T; git -C $R branch -D $BR"
        die "series does not apply cleanly to $TAG"
    fi
    M=$(git -C "$T" rev-list --count "$TAG..HEAD")
    [ "$M" = "$N" ] || { echo "NOTE: $N commits became $M, the missing ones are already in $TAG:"; git -C "$R" range-diff --no-color "$OLDTAG..$OLD" "$TAG..$BR" | grep -E '^ *[0-9]+:.* < ' || true; }
fi
[ "$(git -C "$T" symbolic-ref -q --short HEAD)" = "$BR" ] || die "$T is not on branch $BR"
git -C "$T" merge-base --is-ancestor "$TAG" HEAD || die "$BR is not based on $TAG (finish or redo the rebase)"
[ -z "$(git -C "$T" status --porcelain --untracked-files=no)" ] || die "uncommitted changes in $T (git -C $T status)"
cd "$T"
[ "$(make -s kernelversion)" = "$VER" ] || die "Makefile says $(make -s kernelversion), not $VER"
echo "$(git rev-list --count "$TAG..HEAD") commits on $TAG, HEAD $(git log -1 --format='%h %s')"
[ -z "$PREP" ] || { say "prepared only, not building: $T"; exit 0; }

# ---- 2. config
M=(make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION=)
say "config for $V"
CFG=${CONFIG:-$(ls -d "$OUT"/*/out/config "$HOME"/opi4a-linux-"$SERIES".*/.config 2>/dev/null | xargs -r ls -t | head -1 || true)}
[ -n "$CFG" ] || CFG=$TOP/kernel/config-v7.3.8
[ -n "$CFG" ] && [ -s "$CFG" ] || die "no base config found, pass CONFIG=/path/to/config"
echo "base: $CFG"
B=$(mktemp); trap 'rm -f "$B"' EXIT; cp "$CFG" "$B"; cp "$B" .config
scripts/config --set-str LOCALVERSION "$SUF" --disable LOCALVERSION_AUTO
"${M[@]}" olddefconfig > /dev/null
scripts/diffconfig "$B" .config || true
for c in $CRIT; do
    a=$(grep -E "^CONFIG_$c=" "$B" || true); b=$(grep -E "^CONFIG_$c=" .config || true)
    [ -n "$b" ] && [ "$a" = "$b" ] || { rm -f .config; die "CONFIG_$c changed: '${a:-unset}' -> '${b:-unset}'"; }
done

"${M[@]}" prepare > /dev/null
REL=$(cat include/config/kernel.release); [ "$REL" = "$V" ] || die "release is $REL, expected $V"

# ---- 3. build
K=$OUT/$V; LOG=$OUT/$V.build.log; mkdir -p "$OUT"
[ ! -e "$K.tar" ] || die "$K.tar already exists: use another SUFFIX or delete it"
say "building with $(nproc) jobs, log: $LOG"
S=$SECONDS
"${M[@]}" -j"$(nproc)" Image modules "allwinner/$DTS.dtb" > "$LOG" 2>&1 ||
    { grep -nE 'error:|Error [0-9]|undefined reference' "$LOG" | head -20; die "build failed, see $LOG"; }
echo "built in $(( (SECONDS - S) / 60 )) min, warnings: $(grep -c 'warning:' "$LOG" || true)"
[ "$(cat include/config/kernel.release)" = "$V" ] || die "release is $(cat include/config/kernel.release), expected $V"

# ---- 4. kit
say "packing"
rm -rf "$K"; mkdir -p "$K/out/modules"
"${M[@]}" INSTALL_MOD_STRIP=1 INSTALL_MOD_PATH="$K/inst" modules_install > "$K/modules_install.log" 2>&1 || die "modules_install, see $K/modules_install.log"
mv "$K/inst/lib/modules/$V" "$K/out/modules/$V"; rm -f "$K/out/modules/$V"/{build,source}
for m in $MODS; do [ -n "$(find "$K/out/modules" -name "$m.ko*")" ] || die "module $m.ko is missing"; done
if [ "$LOOPBACK" != none ]; then
    b=$K/loopback; mkdir "$b"; cp "$LOOPBACK"/v4l2loopback*.[ch] "$b/"; rm -f "$b"/*.mod.c
    echo 'obj-m := v4l2loopback.o' > "$b/Kbuild"
    "${M[@]}" M="$b" modules > "$b/build.log" 2>&1 || { tail -5 "$b/build.log"; die "v4l2loopback did not build"; }
    mkdir -p "$K/out/modules/$V/updates"
    aarch64-linux-gnu-strip --strip-debug -o "$K/out/modules/$V/updates/v4l2loopback.ko" "$b/v4l2loopback.ko"
    echo "v4l2loopback srcversion: $(modinfo -F srcversion "$b/v4l2loopback.ko")"
fi
cp arch/arm64/boot/Image "$K/out/"; cp "arch/arm64/boot/dts/allwinner/$DTS.dtb" "$K/out/board.dtb"
cp .config "$K/out/config"; echo "$V" > "$K/out/kernel.release"
git log --oneline "$TAG..HEAD" > "$K/out/git.txt"
git bundle create -q "$K/out/series.bundle" "$TAG..$BR"   # source backup travels with the kit
scripts/dtc/dtc -q -I dtb -O dts "$K/out/board.dtb" > "$K/board.dts"
sed -n '/mmc@4022000 {/,/};/p' "$K/board.dts" > "$K/mmc2.txt"
grep -q 'max-frequency = <0x3197500>' "$K/mmc2.txt" && ! grep -qE 'hs200|hs400|mmc-ddr' "$K/mmc2.txt" || die "dtb lost the eMMC fix"
grep -q 'allwinner,sunxi-cedar-ve' "$K/board.dts" && grep -q 'allwinner,bypass-mask = <0x73>' "$K/board.dts" || die "dtb is not the cedarc variant"
( cd "$K/out" && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS )
tar -C "$K/out" --owner=0 --group=0 -cf "$K.tar" .
rm -rf "$K/inst"
say "READY: $(ls -lh "$K.tar" | awk '{print $5}'), $(find "$K/out/modules" -name '*.ko' | wc -l) modules"
sha256sum "$K.tar"
echo; echo "copy:    scp $K.tar USER@BOARD:"
echo "board:   sudo bash kernel.sh install $V.tar"
