#!/bin/sh
# Set up the sensor and the CSI pipeline: 1920x1080 RAW10, fixed exposure and gains. Run by imx219-init.service.
# imx219-init.sh --find   only show the devices
set -e
name() { for d in /sys/class/video4linux/v4l-subdev*; do case "$(cat "$d/name" 2>/dev/null)" in $1*) echo "/dev/${d##*/}"; return 0 ;; esac; done; return 1; }
media() { for m in /dev/media*; do media-ctl -d "$m" -p 2>/dev/null | grep -q '"sun6i-mipi-csi2"\|: sun6i-mipi-csi2 ' && { echo "$m"; return 0; }; done; return 1; }
i=0
until S=$(name imx219) && M=$(media) && [ -c /dev/video0 ]; do
    i=$((i+1)); [ $i -le 100 ] || { echo "IMX219 camera not found after 20 s" >&2; exit 1; }
    sleep 0.2
done
echo "sensor $S, media $M"
[ "${1:-}" != --find ] || exit 0
F=SRGGB10_1X10
v4l2-ctl -d "$S" --set-subdev-fmt=pad=0,width=1920,height=1080,code=$F
media-ctl -d "$M" -V "\"sun6i-mipi-csi2\":0 [fmt:$F/1920x1080 field:none]"
media-ctl -d "$M" -V "\"sun6i-csi-bridge\":0 [fmt:$F/1920x1080 field:none]"
v4l2-ctl -d /dev/video0 --set-fmt-video=width=1920,height=1080,pixelformat=RG10
v4l2-ctl -d "$S" --set-ctrl "exposure=${EXPOSURE:-1759},analogue_gain=${ANALOGUE_GAIN:-232},digital_gain=${DIGITAL_GAIN:-512}"
