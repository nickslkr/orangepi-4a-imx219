# Kernel series for Linux 7.3.8

- `series-v7.3.8.bundle`: the complete history on top of the kernel.org tag `v7.3.8`, branch `opi4a-7.3.8`.
  The first commit is a squashed import of the Armbian sunxi 7.3 patches. It is
  not our work and is there only to give the rest an exact base.
- `patches-v7.3.8/`: the other 37 commits as patches, for reading. They need that base.
- `config-v7.3.8`: kernel configuration of the test board.
- `patches-v7.2.6/`, `current-working-tree/`: the first version, kept for reference.

```sh
git clone --depth 1 --branch v7.3.8 https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git
cd linux
git fetch /path/to/series-v7.3.8.bundle opi4a-7.3.8:opi4a-7.3.8
git checkout opi4a-7.3.8
cp /path/to/config-v7.3.8 .config
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"$(nproc)" Image modules allwinner/sun55i-t527-orangepi-4a-cedarc.dtb
```

This is the source of the kernel on the test board, without one unused staging
driver and with commits regrouped by author. The device tree is byte-identical.
The regrouped series itself has not been built yet.
