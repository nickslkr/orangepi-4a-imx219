#!/bin/sh
# Wait (max 60 s) until /dev/video10 has the I420 format set by the producer.
i=0
while [ $i -lt 300 ]; do
  v4l2-ctl -d /dev/video10 --get-fmt-video 2>/dev/null | grep -q YU12 && exit 0
  i=$((i+1)); sleep 0.2
done
echo "no I420 format on /dev/video10 after 60 s" >&2
exit 1
