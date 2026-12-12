# Orange Pi 4A (Allwinner T527 / A523) + Sony IMX219 camera

Kernel patches and userspace for running a Sony IMX219 MIPI camera on the
Orange Pi 4A: **1920x1080 at 30 fps**, debayer, noise reduction and colour on
the GPU, JPEG and H.264 in the hardware video engine, MJPEG over HTTP and H.264
over WebRTC. Tested on Linux 7.3.8.

> **Status: experimental, running on one board** (as a 3D printer
> camera). This is out-of-tree work, not an upstream-ready driver set.
> Only one Orange Pi 4A and one IMX219 module have been tested.

## Pipeline

```text
Sony IMX219, 1920x1080 RAW10, 2 MIPI lanes
   |
   v
A523 D-PHY + MIPI CSI-2 receiver -> sun6i-csi -> /dev/video0   (kernel)
   |  dma-buf, no CPU copy
   v
Mali-G57, GLES 3.1 compute (Panfrost)                          (userspace)
   hot pixels, noise reduction, debayer, colour, I420
   |  one CPU copy, about 2 ms
   v
v4l2loopback /dev/video10
   |
   v
camserver: one reader, Allwinner VE hardware encoders
   |-- JPEG  -> HTTP MJPEG   /   /stream   /snapshot      :8083
   `-- H.264 -> RTP -> MediaMTX -> WebRTC /imx219         :8889
```

## Results

Orange Pi 4A, Linux 7.3.8, all filters on, measured on the board itself
(network not included), static scene, 5 minutes of MJPEG at quality 75:

| | |
|---|---|
| Frame rate | 30.01 fps |
| Frame interval | stdev 0.7 ms, p95 34.3 ms, max 35.6 ms |
| Frames lost in capture | 0 |
| GPU time per frame | 16.1 ms average, 21.1 ms max (budget 33.3 ms) |
| JPEG size / stream | 208 KiB per frame / 51 Mbit/s |

MJPEG and H.264 at the same time, 90 seconds (H.264 at 6 Mbit/s):

| | |
|---|---|
| Frame rate | 30 fps in both streams |
| MJPEG frame interval | stdev 1.0 ms, max 42.4 ms |
| Encoding time per frame | JPEG 9.5 ms + H.264 8.1 ms |
| CPU, camserver | about 19 % of one core |
| CPU, MediaMTX with two viewers | about 26 % of one core |

Each format is encoded only while somebody watches it.

How it got here:

| | Frame rate | Producer CPU |
|---|---|---|
| October 2026: OpenCL, software JPEG | about 10 fps | - |
| OpenCL, hardware JPEG | 30 fps | about 109 % of one core |
| Now: GLES + dma-buf, hardware JPEG | 30 fps | about 13 % |

The 10 fps limit described in the first version of this README was a userspace
limit and no longer applies. The old text is kept in
[docs/README_2026-10-04.md](docs/README_2026-10-04.md).

## What is in the kernel series

Base: Linux 7.3.8 + the Armbian sunxi 7.3 patches. See
[kernel/README.md](kernel/README.md) for the files and build commands.

- A523 MIPI CSI-2 receiver, D-PHY and CSI capture support, with bindings
- Device Tree for the IMX219 on the Orange Pi 4A (I2C0, MCLK, power-down, MIPI2)
- CSI clock and IOMMU fixes; cacheable capture buffers on request
- IMX219 two-lane link at 360 MHz instead of 456 MHz
- `cedar-ve`: driver for the Allwinner video engine
- correct eMMC clock parents, and eMMC limited to DDR52 (see below)

Two board files exist. `sun55i-t527-orangepi-4a-cedarc.dts` is the one to use:
hardware JPEG does **not** work with the plain `sun55i-t527-orangepi-4a.dts`,
because the two describe the video engine for different drivers.

The boot failure `unsupported bridge format 0x0000` from the 7.2.6 version is
fixed in this series: both bridge pads now get a default format.

### eMMC clock: worth checking on other A523/T527 boards

The Armbian 7.3 patch used here listed the `mmc2` clock parents in a different
order from mainline. The kernel believed it had selected `pll-periph1-600M`
while the hardware was running from `pll-periph0-800M`, so the eMMC clock was
4/3 of the reported value: 66.7 MHz instead of 50 MHz in DDR52.

This series restores the mainline order. On the test board the kernel and the
clock register now agree. HS200, which had failed on this board before, then
passed a short **read-only** test at a real 150 MHz. The wrong clock is the
likely cause of the earlier failures, but that is not proven, and HS200 writes
have not been tested. The board therefore stays on DDR52.

Armbian's main branch no longer appeared to carry the changed order when this
was checked in December 2026.

## Image processing

Everything runs in two GLES compute passes and is set in
`/etc/imx219/camera.env`:

| Variable | Used value | Meaning |
|---|---|---|
| `BLC` | `64` | black level (10-bit) |
| `GAIN` | `1.38 1 2.08` | white balance, R G B |
| `CCM` | 9 numbers | colour correction matrix |
| `GAMMA` | `0.55` | output exponent |
| `NR` | `6` | spatial noise reduction, `0` = off |
| `TNR` | `0.8` | temporal noise reduction weight, `0` = off |
| `TNR_T` | `2` | motion threshold |
| `TNR_G` | `2` | ghost guard: lower = less ghosting, more noise, `0` = off |
| `HOTPIX` | `1` | hot and dead pixel removal |

White balance and colour were tuned by eye for one LED-lit printer enclosure.
**They are fixed values, not automatic**: expect to change them for another
light. The noise model was measured at maximum analogue gain and 2x digital
gain, and may need changing for other settings.

The filters also make the MJPEG stream smaller: from 87 Mbit/s without them to
about 43-54 Mbit/s at the same quality. The scene was not identical between the
runs, so treat this as approximate.

### H.264 colour range

The picture is full range (0..255) with BT.601 maths, like JPEG. `camserver`
writes this into the H.264 stream. Without it, players usually assume 16..235
and stretch the contrast, which makes noise about 1.15 times stronger and clips
the highlights.

## Requirements

- Orange Pi 4A, IMX219 module on the MIPI connector
- a kernel built from this series
- Mesa with Panfrost, EGL and GLES 3.1 (tested: 25.0.7 on Debian 13)
- `v4l2loopback` with the patches from this repository (0.15.3 base)
- Allwinner CedarC userspace headers and libraries for hardware JPEG and H.264.
  They are proprietary vendor files and are **not** included here.
- for WebRTC: [MediaMTX](https://github.com/bluenviron/mediamtx) (tested:
  1.21.4), not included here
- `v4l-utils`, `pkg-config` and the EGL, GLES and libdrm development packages

## Building the kernel

`tools/build-kernel.sh` runs on a PC with an `aarch64-linux-gnu-` toolchain. It
moves the series to a given 7.3.x tag, builds it and packs a kit for the board.
The first run downloads the kernel source. `LOOPBACK` is the `v4l2loopback`
source with the patches from [v4l2loopback/](v4l2loopback/):

```sh
LOOPBACK=~/v4l2loopback bash tools/build-kernel.sh 7.3.8
```

If a patch does not apply, it stops and names the patch and the files. It also
stops if one of the camera, video engine, GPU, eMMC or Wi-Fi options disappears
from the kernel configuration.

On the board:

```sh
sudo bash kernel.sh install 7.3.8+.tar    # does not change what boots
sudo bash kernel.sh switch 7.3.8+         # boot it from the next reboot
sudo reboot
sudo bash imx219-selftest.sh              # read-only check, 0 failures expected
```

`sudo bash kernel.sh rollback` selects the previous kernel again. There is **no
automatic rollback**: if a kernel does not boot, you need the serial console to
start the old one from U-Boot. Have UART access before you switch.

## Building and installing the camera services

On the board, with the kernel and `v4l2loopback` already working:

```sh
make -C userspace                      # CEDARC=DIR if CedarC is not in /opt/cedarc/usr
sudo bash tools/install-camera.sh install --mediamtx /path/to/mediamtx
```

Without `--mediamtx` only MJPEG is installed. Then open:

- MJPEG: `http://BOARD:8083/`, one picture: `http://BOARD:8083/snapshot`
- WebRTC: `http://BOARD:8889/imx219`

In Fluidd use the camera type *WebRTC (MediaMTX)* with the second address.
**Neither address has a password**: use them in a trusted home network only.

`sudo bash tools/install-camera.sh uninstall` removes the services. The
installer stops without changing anything if it finds services of the same name
from somewhere else. It has been tested in a staging directory; the author's
board runs the same programs, but with an older service layout.

## Known limitations

- Slight ghosting behind moving objects is possible. Lower `TNR_G`, `TNR` or
  `TNR_T` to reduce it, at the cost of more noise and a larger stream.
- No automatic exposure or white balance.
- MJPEG needs about 50 Mbit/s per client, which can stutter over Wi-Fi. Use
  H.264 (about 10 Mbit/s) or a 5 GHz network. On 2.4 GHz a microwave oven was
  enough to freeze the video here.
- H.264 sends a key frame every 2 seconds: the picture can take that long to
  appear, or to recover after a lost packet.
- `v4l2loopback` gives the camera to one reader at a time, so `camserver` must be
  the only program that opens `/dev/video10`.
- GPU output still goes through `v4l2loopback`: the producer copies each frame
  into it, the module makes a second copy for `read()` users (see
  [v4l2loopback/](v4l2loopback/)), and `camserver` makes a third one into the
  encoder's buffer.
- The GPU is pinned to 600 MHz while the camera runs. With the default governor
  the processing time varied from 9 to 17 ms and frame intervals were uneven.
- **Do not `kill -9` `camserver`.** A video engine client that dies in the
  middle of a job can hang the memory bus and the whole board. The included
  driver has ut-slayer's fix for this, but it has not been stress-tested here.
  Stop the process with `systemctl stop`.
- A long soak test on 7.3.8 has not been done yet.

## Plans

- long soak test on 7.3.8
- port to 7.4 once Armbian has a 7.4 sunxi series. In a trial on 7.4-rc6, 18 of
  the 25 patches applied cleanly, 2 needed a three-way merge and 5 conflicted
- GPU to video engine without the CPU copy

## Repository layout

```text
kernel/patches-v7.3.8/   current series
kernel/patches-v7.2.6/   first series, kept for reference
userspace/gles/          GPU producer
userspace/camserver/     JPEG + H.264 server
userspace/opencl/        old OpenCL producer, kept for reference
v4l2loopback/            patches for the loopback module
tools/                   camera installer, kernel build and install, tests
systemd/, config/        services and settings
docs/, results/          notes, history and measurements
```

## Credits

This project includes and builds on other people's code. Main sources:

- **Juan Manuel López Carrillo**
  ([ut-slayer/orangepi-4a-mainline](https://github.com/ut-slayer/orangepi-4a-mainline)):
  the `cedar-ve` video engine driver, GPU clock and OPP patches, and most of the
  `-cedarc` board file
- **Ondřej Jirman (megi)**: the `sun6i-csi` patches this series sits on
- **Marvin Wewer, Jernej Škrabec, Juan Sanchez, serg987** and the **Armbian**
  project: A523 IOMMU, clock and board support
- **Raspberry Pi / libcamera**: IMX219 colour matrix
- **Shih-Yuan Lee (FourDollars)**: `v4l2loopback` buffer queue fixes (PR #656)
- **MediaMTX** (aler9 and contributors): WebRTC server
- **v4l2loopback** authors, **Mesa / Panfrost** developers
- **Allwinner, Orange Pi, Avaota**: vendor kernels used as hardware references

[CREDITS.md](CREDITS.md) lists exactly which part came from whom.

## AI assistance

AI tools were used extensively: ChatGPT (OpenAI) for the first version, and
Claude (Anthropic) for the 7.3 version. They helped with kernel and vendor
source analysis, writing code and scripts, debugging, measurements and this
documentation. During the 7.3 work Claude Code also ran directly on the board,
under the author's supervision.

All results above come from tests on the real hardware, not from predictions.

## Warning

Kernel, Device Tree and eMMC changes can make a board unbootable or damage
data. Make a backup and check every step for your own system. The author takes
no responsibility for any damage.

## Author and license

Nick Sl, [nickslkr](https://github.com/nickslkr)

Original material in `userspace/`, `tools/`, `docs/`, `results/`,
`references/`, `systemd/`, `config/` and this README is under the MIT License
([LICENSES/MIT.txt](LICENSES/MIT.txt)).

Kernel patches and kernel-derived files under `kernel/` follow the licenses of
the Linux kernel and of the files they modify. The FFmpeg patch under `ffmpeg/`
follows the FFmpeg license. SPDX and copyright notices in individual files take
precedence.
