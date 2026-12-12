#!/bin/bash
# Install the camera services. Build first: make -C userspace
#   sudo bash tools/install-camera.sh install [--user NAME] [--address IP] [--mediamtx FILE]
#   sudo bash tools/install-camera.sh uninstall
# --user      account that runs the services (default: the one that called sudo)
# --address   address of the board for WebRTC (default: found automatically)
# --mediamtx  MediaMTX binary (https://github.com/bluenviron/mediamtx); without it there is MJPEG only
# An existing /etc/imx219/camera.env is kept. DESTDIR=DIR installs into a directory, without starting anything.
set -euo pipefail
R=$(dirname "$(dirname "$(readlink -f "$0")")"); D=${DESTDIR:-}; CEDARC=${CEDARC:-/opt/cedarc/usr}
L=$D/usr/local/libexec/imx219; E=$D/etc/imx219; U=$D/etc/systemd/system; S="imx219-init imx219-producer imx219-camserver imx219-webrtc"
CMD=${1:-}; shift || true
USR=${SUDO_USER:-$(id -un)}; ADDR=; MTX=
while [ $# -gt 0 ]; do
    [ $# -ge 2 ] || { echo "$1 needs a value"; exit 1; }
    case "$1" in --user) USR=$2 ;; --address) ADDR=$2 ;; --mediamtx) MTX=$2 ;; *) echo "unknown option $1"; exit 1 ;; esac; shift 2
done
[ -n "$D" ] || [ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
sys() { [ -n "$D" ] || systemctl "$@"; }
ours() { [ ! -e "$1" ] || head -1 "$1" | grep -qx '# orangepi-4a-imx219'; }
for s in $S; do ours "$U/$s.service" || { echo "$U/$s.service exists and is not from this project: nothing changed"; exit 1; }
    [ ! -d "$U/$s.service.d" ] || { echo "$U/$s.service.d exists and could override this service: nothing changed"; exit 1; }; done
case "$CMD" in
install)
    [ "$USR" != root ] || { echo "give a normal account: --user NAME"; exit 1; }
    id "$USR" > /dev/null
    for f in "$R/userspace/gles/imx219_gles_producer" "$R/userspace/camserver/camserver" ${MTX:+"$MTX"}; do [ -f "$f" ] || { echo "$f is missing (make -C userspace)"; exit 1; }; done
    for c in v4l2-ctl media-ctl; do command -v $c > /dev/null || { echo "$c is missing (package v4l-utils)"; exit 1; }; done
    [ -n "$ADDR" ] || ADDR=$(ip -4 route get 1.1.1.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p')
    if [ -n "$MTX" ] && [ -z "$ADDR" ]; then echo "address not found: --address IP"; exit 1; fi
    sys stop imx219-webrtc imx219-camserver imx219-producer 2>/dev/null || true
    install -d "$L" "$E" "$U" "$D/etc/modprobe.d" "$D/etc/modules-load.d" "$D/etc/udev/rules.d"
    install -m 755 "$R/userspace/gles/imx219_gles_producer" "$R/userspace/camserver/camserver" "$R/tools/imx219-init.sh" "$R/tools/wait-video10.sh" "$L/"
    [ -e "$E/camera.env" ] || install -m 644 "$R/config/camera.env" "$E/"
    install -m 644 "$R/config/modprobe.d/imx219-loopback.conf" "$D/etc/modprobe.d/"
    install -m 644 "$R/config/modules-load.d/imx219-loopback.conf" "$D/etc/modules-load.d/"
    install -m 644 "$R/config/60-imx219.rules" "$D/etc/udev/rules.d/"
    if [ -n "$MTX" ]; then install -m 755 "$MTX" "$L/mediamtx"; sed "s/@ADDRESS@/$ADDR/" "$R/config/mediamtx.yml" > "$E/mediamtx.yml"; chmod 644 "$E/mediamtx.yml"
    else S=${S% imx219-webrtc}; fi
    for s in $S; do sed "s|@USER@|$USR|; s|@CEDARC@|$CEDARC|" "$R/systemd/$s.service" > "$U/$s.service"; chmod 644 "$U/$s.service"; done
    [ -n "$D" ] && { echo "installed into $D"; exit 0; }
    udevadm control --reload; udevadm trigger --subsystem-match=dma_heap --subsystem-match=misc; modprobe v4l2loopback
    systemctl daemon-reload; systemctl enable --now $S
    sleep 5; for s in $S; do echo "$s: $(systemctl is-active $s || true)"; done
    echo "MJPEG: http://$ADDR:8083/    ${MTX:+WebRTC: http://$ADDR:8889/imx219}" ;;
uninstall)
    sys disable --now imx219-webrtc imx219-camserver imx219-producer imx219-init 2>/dev/null || true
    for s in $S; do rm -f "$U/$s.service"; done
    rm -f "$L"/{imx219_gles_producer,camserver,mediamtx,imx219-init.sh,wait-video10.sh} "$D/etc/udev/rules.d/60-imx219.rules"
    rmdir "$L" 2>/dev/null || true
    sys daemon-reload; echo "removed; the settings in $E and the v4l2loopback configuration stay" ;;
*) sed -n '2,9s/^# \{0,1\}//p' "$0"; exit 1 ;;
esac
