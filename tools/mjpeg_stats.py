#!/usr/bin/env python3
"""Measure an MJPEG HTTP stream: FPS, frame interval jitter, JPEG size.
usage: mjpeg_stats.py [URL] [SECONDS]
default: http://127.0.0.1:8083/ 15
"""
import statistics
import sys
import time
import urllib.request

url = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8083/"
dur = float(sys.argv[2]) if len(sys.argv) > 2 else 15.0

r = urllib.request.urlopen(url, timeout=5)
buf = b""
stamps, sizes = [], []
start = time.monotonic()
total = 0
while time.monotonic() - start < dur:
    chunk = r.read1(262144)
    if not chunk:
        break
    total += len(chunk)
    buf += chunk
    while True:
        soi = buf.find(b"\xff\xd8")
        if soi < 0:
            buf = buf[-1:]
            break
        eoi = buf.find(b"\xff\xd9", soi + 2)
        if eoi < 0:
            buf = buf[soi:]
            break
        stamps.append(time.monotonic())
        sizes.append(eoi + 2 - soi)
        buf = buf[eoi + 2:]

el = time.monotonic() - start
if len(stamps) < 3:
    print(f"only {len(stamps)} frames in {el:.1f} s from {url}")
    sys.exit(1)
d = sorted((b - a) * 1000 for a, b in zip(stamps, stamps[1:]))
n = len(d)
print(f"{url}  {el:.1f} s")
print(f"frames {len(stamps)}  fps {len(stamps) / el:.2f}")
print(f"interval ms: mean {statistics.mean(d):.1f}  stdev {statistics.stdev(d):.1f}  "
      f"p5 {d[int(0.05 * n)]:.1f}  p95 {d[int(0.95 * n)]:.1f}  max {d[-1]:.1f}  "
      f">50ms: {sum(x > 50 for x in d)}")
print(f"jpeg KiB: mean {statistics.mean(sizes) / 1024:.0f}  max {max(sizes) / 1024:.0f}  "
      f"stream {total * 8 / el / 1e6:.1f} Mbit/s")
