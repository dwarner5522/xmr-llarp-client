# ARM-xmr-miner

A RandomX (Monero, `rx/0`) CPU miner for 64-bit ARM single-board computers,
built for the **Orange Pi 5** family (Rockchip RK3588 / RK3588S:
4× Cortex-A76 + 4× Cortex-A55). It is the RandomX part of BRSMiner, ported to
ARM. RandomX is the only algorithm, and there is **no developer fee**.

## What came from BRSMiner, and what is new

Kept from BRSMiner:
- The RandomX worker loop, with pipelined hashing (`randomx_calculate_hash_first/next/last`),
  a shared 2 GB dataset, and safe re-seeding while mining.
- The Monero pool client (CryptoNote JSON-RPC: login, job, submit, keepalived).
- Failover pools, TLS, SOCKS5 proxy, DNS-over-HTTPS, watchdogs and auto-restart.
- The statistics API and dashboard, the log file, and `--setup`.
- RandomX 1.2.1 (vendored). It already contains an ARM64 JIT compiler and uses the
  ARMv8 Crypto Extensions for hardware AES.

Removed: everything x86-specific or not RandomX. That covers `cpuid`, MSR
tweaks, CUDA/NVML GPU mining, yespower, VerusHash, Pearl and Quantus.

New for ARM:
- **big.LITTLE detection**: core types come from `/proc/cpuinfo` (MIDR part
  numbers, e.g. `0xd0b` = Cortex-A76) and the kernel's `cpu_capacity`. Threads
  are placed on the fast cores first (RK3588: CPUs 4–7, then 0–3).
- **`--cpu-cores all|big|little`** picks the core class. Use `big` for the A76 cores
  only.
- **SoC temperature** from `/sys/class/thermal` (RK3588 `soc`, `bigcore0/1`,
  `littlecore` sensors), shown in the stats and API.
- **`--cpu-off-temperature <C>`** pauses mining when the SoC gets that hot and
  resumes 5 °C lower. **`--shutdown-temperature <C>`** powers the board off.
- **Transparent huge pages**: RandomX's memory is `madvise(MADV_HUGEPAGE)`d
  when reserved huge pages are not available (the Armbian / Orange Pi OS
  default). This is a small patch in `third_party/randomx/src/virtual_memory.c`.
- **`--benchmark <sec>`** is an offline hashrate test that needs no pool or
  wallet. Use it to compare `--cpu-cores` settings and to check for thermal
  throttling.
- **`--list-devices`** prints the board, SoC, per-core types and clocks, L2/L3
  caches, memory and huge-page state, and every thermal sensor.
- **`--randomx-light-mode`** uses 256 MB instead of about 2.3 GB, for boards
  with less than 4 GB of RAM. It is much slower.
- **`-DARCH=rk3588`** is a build target tuned for Cortex-A76 (ARMv8.2-A + crypto),
  for portable or cross-compiled binaries.

## Install on the Orange Pi 5 (one step)

Copy `arm-xmr-miner-1.0.0.tar.gz` to the board, then:

```sh
tar xzf arm-xmr-miner-1.0.0.tar.gz
cd arm-xmr-miner-1.0.0
./install.sh                     # installs build tools, builds, self-tests, installs to /opt/arm-xmr-miner
```

Optional extras:

```sh
./install.sh --hugepages         # also reserve huge pages at every boot (about 2.5 GB of RAM)
./install.sh --service --pool pool.supportxmr.com:443 --tls --wallet <XMR address> --worker opi5
                                 # also install and start a systemd service (mines at boot)
```

Run `./install.sh --help` for every option.

## Build by hand on the Orange Pi 5

Any 64-bit OS works (Armbian, Orange Pi OS, Ubuntu, Debian):

```sh
sudo apt install build-essential cmake libssl-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release        # -march=native for this board
cmake --build build -j"$(nproc)"
./build/arm-xmr-miner --self-test
./build/arm-xmr-miner --list-devices
```

### Cross-compile on an x86-64 PC

```sh
sudo apt install g++-aarch64-linux-gnu
# plus libssl-dev for arm64 (enable the arm64 multiarch / ports repo), then:
cmake -S . -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake -DARCH=rk3588
cmake --build build-arm64 -j
```

Copy `build-arm64/arm-xmr-miner` to the board. It links against the
board's `libssl3`.

## Quick start

```sh
# Reserve huge pages for full speed (about 2.5 GB of RAM; resets at reboot)
sudo sysctl -w vm.nr_hugepages=1280

./build/arm-xmr-miner -o pool.supportxmr.com:443 --tls true -u <your XMR address> --worker opi5

# Fast cores only, with a thermal guard and the dashboard on the LAN
./build/arm-xmr-miner -o <pool>:<port> -u <XMR address> --cpu-cores big \
    --cpu-off-temperature 80 --api-enable --api-host 0.0.0.0

# Interactive: writes a start script for you
./build/arm-xmr-miner --setup
```

To keep huge pages after a reboot:
`echo vm.nr_hugepages=1280 | sudo tee /etc/sysctl.d/60-hugepages.conf`.
On a 4 GB board this leaves about 1.5 GB for the OS. That is fine for a
headless miner. If you can't spare it, skip huge pages; transparent huge
pages are used automatically.

### Tuning on RK3588

1. Run `./build/arm-xmr-miner --benchmark 60` (all 8 cores), then
   `--benchmark 60 --cpu-cores big`. The A55 cores add some hashrate, but they
   also add heat and memory traffic.
2. Cooling matters. The RK3588 throttles at about 85 °C, and the stats line shows the
   current A76/A55 clocks so you can spot it. A heatsink and fan are strongly
   recommended for 24/7 mining.
3. For the most consistent hashrate, set the `performance` cpufreq governor:
   `echo performance | sudo tee /sys/devices/system/cpu/cpufreq/policy*/scaling_governor`.
4. `--randomx-use-1gb-pages` only helps if your kernel has 1 GB huge pages
   configured. Most SBC kernels do not.

### Run at boot (systemd)

Edit the wallet, pool and paths in `contrib/arm-xmr-miner.service`, then:

```sh
sudo cp contrib/arm-xmr-miner.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now arm-xmr-miner
journalctl -u arm-xmr-miner -f
```

## Command line

```
Pool (',' separates failover pools):
  -o, --pool <host:port[,..]>      stratum+ssl:// or --tls true for TLS
  -u, --wallet <addr[,..]>         --worker <name>, -p/--password <pw[!..]>
      --nicehash, --keepalive, --send-stales <true|false>, --job-timeout <sec>
  -a, --algorithm randomx          optional (rx/0 is the only algorithm)
CPU:
  -t, --cpu-threads <n>            default: one per selected core
      --cpu-cores <all|big|little> --cpu-affinity <mask>
      --cpu-threads-percent, --cpu-threads-reduce, --cpu-threads-intensity <1|2|4>,
      --cpu-threads-priority <1-5>, --disable-auto-affinity
      --disable-huge-pages, --randomx-use-1gb-pages, --randomx-light-mode,
      --randomx-init-threads <n>
Thermal:
      --cpu-off-temperature <C>, --shutdown-temperature <C>
Reliability / network:
      --give-up-limit, --retry-time, --main-pool-reconnect, --max-rejected-shares,
      --enable-restart-on-rejected, --max-no-submit-responses, --max-no-share-sent,
      --disable-worker-watchdog, --forced-shutdown, --proxy, --dns-over-https <0-3>
API:
      --api-enable, --api-port (21550), --api-host (127.0.0.1), --api-rig-name,
      --api-miner-restart-url, --api-rig-restart-url, --api-rig-shutdown-url
General:
      --benchmark <sec>, --self-test, --list-devices, --setup, --log-file,
      --log-file-mode, --extended-log, --background, --miner-priority, --startup-script
```

`--api-enable` serves JSON at `http://127.0.0.1:21550/` and a dashboard at
`/stats`. The dashboard shows hashrate, shares, per-thread core type and clock,
and every thermal sensor.

## Testing

```sh
cmake --build build --target axm_testhash
python3 tests/mock_pool.py --port 3334 --diff 2000 --seed-every 3 &
./build/arm-xmr-miner -o 127.0.0.1:3334 -u test
```

The mock pool rebuilds every share and checks it with the reference RandomX
code. `--seed-every N` rotates the RandomX seed to exercise dataset rebuilds.

`tests/fixtures/make_orangepi5.py` writes a fake Orange Pi 5 `/proc` and `/sys`
tree. Point `AXM_SYSROOT` at it to test core detection, placement and
thermal handling on any machine:

```sh
python3 tests/fixtures/make_orangepi5.py /tmp/opi5
AXM_SYSROOT=/tmp/opi5 taskset -c 0-7 ./build/arm-xmr-miner --list-devices
```

**Verified during development** (on an x86-64 PC, with the aarch64 build run
under `qemu-aarch64 -cpu cortex-a76`):
- The aarch64 binary passes the RandomX known-answer tests, with the ARM64 JIT and
  hardware AES.
- Against the mock pool, it got 22/22 shares accepted. Each share was
  re-verified by the x86 reference build, across two seed changes.
- Full 2 GB dataset mode works: dataset build, full-memory VM and benchmark.
- With the Orange Pi 5 fixture: A76/A55 detection, big-cores-first placement,
  `--cpu-cores` and `--cpu-affinity` selection, and thermal pause/resume.

Not yet measured on a physical Orange Pi 5. Emulated hashrates say nothing
about real hardware, so run `--benchmark` on the board.

## Third-party code

- `third_party/randomx`: RandomX 1.2.1, BSD-3-Clause. It has two small patches in
  `src/virtual_memory.c` (1 GB pages and transparent huge pages) and an `rk3588`
  target in its `CMakeLists.txt`.
- `third_party/nlohmann`: nlohmann/json 3.11.3, MIT.

Only mine on hardware you own or are authorized to use.
