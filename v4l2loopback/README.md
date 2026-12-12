# v4l2loopback patches

The producer writes frames to `/dev/video10`, a
[v4l2loopback](https://github.com/v4l2loopback/v4l2loopback) device. These
patches apply to upstream commit `94d18a5` (0.15.3 plus later fixes).

| Patch | Author | What it does |
|---|---|---|
| 0001–0004 | Shih-Yuan Lee (FourDollars) | [Pull request #656](https://github.com/v4l2loopback/v4l2loopback/pull/656), unchanged: buffer queue handling, blocking `DQBUF`, `STREAMOFF`. Not merged upstream as of December 2026 |
| 0005 | this project | `REQBUFS` from a reader no longer resets the writer's buffer queue |
| 0006 | this project | `read()` gets a copy of the completed frame, so it cannot be torn |

## Use

```sh
git clone https://github.com/v4l2loopback/v4l2loopback.git ~/v4l2loopback
cd ~/v4l2loopback
git checkout -b imx219 94d18a5
git am /path/to/this/repository/v4l2loopback/*.patch
```

Then pass the directory to the kernel build as `LOOPBACK=~/v4l2loopback`.

`modinfo -F srcversion v4l2loopback` of the module used on the board is
`91BC99E5931ED022529E258`. It covers `v4l2loopback.c` without whitespace and
comments, and this series gives the same value.

## Limits

- 0006 costs one more copy of every frame, also when nobody calls `read()`.
  `camserver` uses `mmap` and does not need it. It is here because this is the
  module the board was tested with.
- 0006 holds `image_mutex` while copying to user space. A process that calls
  `read()` and `mmap()` on the device from different threads at the same time
  could deadlock. This was found by reading the code, not seen in practice.
- 0006 does not change what `mmap` readers see: they share the buffers with the
  writer.

The patches are under the same license as v4l2loopback (GPL-2.0-or-later).
