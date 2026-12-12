# Credits and code origin

This project builds on other people's work. This file lists what was taken from
whom. The main sources were checked by comparing the code line by line with the
original repositories (December 2026).

If something is missing or credited wrongly, please open an issue.

## Code included in the kernel series

| Part | Origin | Author |
|---|---|---|
| `cedar-ve` driver (`/dev/cedar_dev`), including the later memory-bounds, locking and "client dies mid-job" fixes | [ut-slayer/orangepi-4a-mainline](https://github.com/ut-slayer/orangepi-4a-mainline), patches 0085, 0104, 0110, 0128, 0129, 0131 | Juan Manuel López Carrillo; port of the Allwinner BSP driver (xyliu, yangcaoyuan, Allwinner Technology) |
| `ccu_maskdiv` clock and fractional A523 GPU divider | same repository, patches 0095 and 0096 | Juan Manuel López Carrillo |
| GPU OPP table for the Orange Pi 4A | same repository, patch 0079 | Juan Manuel López Carrillo |
| Video engine node and most of the `-cedarc` board file | same repository, board DTS and patch 0087, on top of the mainline board DTS | Juan Manuel López Carrillo; mainline DTS: Chen-Yu Tsai |

## Code this series is built on

| Part | Author |
|---|---|
| `sun6i-csi` and `sun6i-mipi-csi2` drivers (Linux mainline) | Paul Kocialkowski, Yong Deng and other Linux contributors |
| `imx219` driver (Linux mainline) | Dave Stevenson, Sakari Ailus and other Linux contributors |
| `sun50i-iommu` driver (Linux mainline) | Maxime Ripard and other Linux contributors |
| `sun6i-csi` patches carried by Armbian, including the active-state conversion | Ondřej Jirman (megi) |
| A523 IOMMU and clock patches carried by Armbian | Marvin Wewer, Jernej Škrabec, Juan Sanchez (juanesf), serg987 |
| sunxi kernel packaging and patch maintenance | [Armbian](https://github.com/armbian/build) and its contributors |

## Hardware references

Vendor kernels were used to work out the A523/T527 MIPI CSI-2 receiver, D-PHY
and CSI registers and start-up order:

- [orangepi-xunlong/linux-orangepi](https://github.com/orangepi-xunlong/linux-orangepi),
  branch `orange-pi-5.15-sun55iw3`
- [AvaotaSBC/linux](https://github.com/AvaotaSBC/linux), branch `linux-5.15`

Both contain Allwinner BSP code.

## Userspace

| Part | Origin |
|---|---|
| Colour correction matrix | Derived from the Raspberry Pi IMX219 tuning in [libcamera](https://github.com/raspberrypi/libcamera) (`imx219.json`, 5716 K entry), blended 80/20 with identity |
| `v4l2loopback` | [v4l2loopback](https://github.com/v4l2loopback/v4l2loopback): IOhannes m zmölnig, Vasily Levin, Stefan Diewald, Anton Novikov and others |
| `v4l2loopback` buffer queue fixes | [Pull request #656](https://github.com/v4l2loopback/v4l2loopback/pull/656) by Shih-Yuan Lee (FourDollars), not merged upstream as of December 2026. The module used here is based on it, plus two local changes: `REQBUFS` from a reader leaves the writer's queue alone, and `read()` is served from a frame snapshot |
| Hardware JPEG and H.264 | Allwinner CedarC libraries (proprietary, not included) |
| WebRTC server | [MediaMTX](https://github.com/bluenviron/mediamtx) by aler9 and contributors, MIT License (used as is, not included) |
| GPU driver | Mesa and Panfrost developers |

## Written for this project

A523 CSI capture backend, A523 MIPI CSI-2 and D-PHY support, the IMX219 board
description, the IOMMU bypass mask and upper-DRAM changes, the GLES producer
with its noise reduction, the camera server (MJPEG over HTTP, H.264 over RTP), and the build, install and test
scripts. See the AI assistance section of the README.
