# The client's miner (xmr-llarp-miner)

Copies of the two miners, so the originals stay untouched:

| Directory | Copied from | Used on |
|---|---|---|
| `brsminer/` | `~/Desktop/BRSMiner` | desktops and laptops (x86-64) |
| `arm-xmr-miner/` | `~/Desktop/ARM-xmr-miner` | ARM boards (arm64) |

`../build.sh` builds the right one for the machine into `../bin/xmr-llarp-miner`.

Changes in the copies (marked `xmr-llarp-client` in the source):

- **brsminer:** the RandomX light mode (`--randomx-light-mode`), ported from
  ARM-xmr-miner, touches `Algorithms.h` (`HasherOptions::lightMode`), `Config.h/.cpp`,
  `Miner.cpp` and `hash/RandomXHasher.cpp`. `third_party/cutlass` is left out because
  it's used only by the CUDA backend, and the client builds CPU only
  (`-DBRS_ENABLE_CUDA=OFF`). yespower is built with `-march=native` only when
  `ARCH=native`, so `ARCH=default` builds (the AppImage's) run on any x86-64 CPU.
- **arm-xmr-miner:** unchanged.

Not copied: the build directories, and BRSMiner's `Cache/` and `Autotune/`.
