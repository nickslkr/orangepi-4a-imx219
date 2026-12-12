#!/bin/bash
# Read-only post-boot smoke test: camera, VE, eMMC, stream. Run: sudo bash imx219-selftest.sh
# Exit code = number of failed checks. Does not restart or change anything.
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 99; }
F=0
ok()  { echo "OK    $*"; }
bad() { echo "FAIL  $*"; F=$((F+1)); }
t()   { local n=$1; shift; if "$@" >/dev/null 2>&1; then ok "$n"; else bad "$n"; fi; }
echo "kernel $(uname -r) $(uname -v)"
for s in imx219-producer imx219-camserver; do t "service $s" systemctl is-active $s; done
t "/dev/video0 (CSI)" test -c /dev/video0
t "/dev/video10 (loopback)" test -c /dev/video10
t "/dev/cedar_dev (VE)" test -c /dev/cedar_dev
t "GPU render node" ls /dev/dri/renderD128
for m in imx219 sun6i_mipi_csi2 phy_sun55i_a523_mipi_dphy sunxi_ve v4l2loopback panfrost; do t "module $m" test -d /sys/module/$m; done
t "wlan0 up" grep -qx up /sys/class/net/wlan0/operstate
# eMMC
I=/sys/kernel/debug/mmc2/ios
echo "      eMMC: $(grep -E 'actual|timing' $I | tr -s '\t ' ' ' | tr '\n' ' ')"
if grep -q 'HS200' $I; then bad "eMMC is in HS200 (not validated yet)"; else ok "eMMC not in HS200"; fi
P=$(cat /sys/kernel/debug/clk/mmc2/clk_parent 2>/dev/null)
R=$(python3 -I -c 'import mmap,os,struct
f=os.open("/dev/mem",os.O_RDONLY|os.O_SYNC)
m=mmap.mmap(f,4096,mmap.MAP_SHARED,mmap.PROT_READ,offset=0x2001000)
n=(struct.unpack_from("<I",m,0x838)[0]>>24)&7
print(["hosc","pll-periph0-800M","pll-periph0-600M","pll-periph1-800M","pll-periph1-600M","?","?","?"][n])' 2>/dev/null)
case "$P:$R" in
  hosc:hosc|dcxo*:hosc|osc*:hosc) ok "eMMC clock source $R" ;;
  *) if [ -n "$R" ] && [ "$P" = "$R" ]; then ok "eMMC clock source $R"; else bad "eMMC clock source: kernel=$P hardware=$R"; fi ;;
esac
E=$(dmesg | grep -iE 'mmc2|mmcblk2|4022000|ext4' | grep -iE 'error|fail|timed? ?out' | head -3)
if [ -z "$E" ]; then ok "no eMMC/ext4 errors in dmesg"; else bad "eMMC/ext4 errors:"; echo "$E"; fi
E=$(dmesg | grep -E 'Oops|BUG:|WARNING: |Call trace' | head -3)
if [ -z "$E" ]; then ok "no oops/warnings in dmesg"; else bad "kernel warnings:"; echo "$E"; fi
# Stream
S=$(timeout 40 python3 "$(dirname "$(readlink -f "$0")")/mjpeg_stats.py" http://127.0.0.1:8083/stream 10 2>&1 | tail -3); echo "$S" | sed 's/^/      /'
echo "$S" | awk '/fps/{for(i=1;i<NF;i++) if($i=="fps") v=$(i+1)} END{exit !(v>=29)}' && ok "stream >= 29 fps" || bad "stream >= 29 fps"
J=$(mktemp); curl -s -m 10 -o "$J" http://127.0.0.1:8083/snapshot
t "snapshot decodes" sh -c "ffmpeg -v error -xerror -i '$J' -f null - && [ -s '$J' ]"; rm -f "$J"
echo "=== failed: $F"; exit $F
