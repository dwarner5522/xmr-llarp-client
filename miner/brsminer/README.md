# BRSMiner

A multi-algorithm CPU and NVIDIA GPU cryptocurrency miner for 64-bit Linux,
modeled on the command-line interface described in `SPEC-generic.md`, with
**no developer fee on any algorithm**. All of your hashrate goes to your own
wallet.

## Build

Requirements: CMake ≥ 3.16, a C++17 compiler, OpenSSL headers (`libssl-dev`).
For GPU mining, also install the CUDA toolkit (12.x). CMake detects it
automatically. Without CUDA, BRSMiner builds CPU-only, or you can force that
with `-DBRS_ENABLE_CUDA=OFF`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/brsminer --self-test      # known-answer tests for every hashing backend
```

The binary is built with `-march=native` for the build machine. To build a binary
for other CPUs, configure with `-DARCH=default`.

## Quick start

```sh
# Monero (RandomX)
./build/brsminer -a randomx -o pool.example.com:3333 -u <XMR wallet> --worker rig1

# Yespower coin over TLS, 8 threads, with the stats API
./build/brsminer -a yespowersugar -o stratum+ssl://pool.example.com:6241 -u <wallet> -t 8 --api-enable

# Verus (VRSC) on the CPU and NVIDIA GPUs (-ac: CPU only, -ag: GPU only)
./build/brsminer -a verushash -o <verus pool>:<port> -u <R... address> --worker rig1

# Quantus (QTC) on NVIDIA GPUs
./build/brsminer -a quantus -o stratum+ssl://<quantus pool>:<port> -u <QTC wallet> --worker rig1

# Pearl (PRL) on NVIDIA GPUs (RTX 30 series or newer)
./build/brsminer -a pearlhash -o <pearl pool>:<port> -u <prl1 wallet> --worker rig1

# CPU and GPU at the same time
./build/brsminer -ac randomx -o xmr.pool:3333 -u <XMR wallet> -ag quantus -o <quantus pool>:<port> -u <QTC wallet>

# Interactive setup: writes a start script for you
./build/brsminer --setup
```

RandomX runs much faster with huge pages. Run as root and BRSMiner reserves
the pages it needs when too few are free (about 2.4 GB on a 32-thread CPU),
then puts the kernel's huge page pools back to their previous sizes on exit
(Ctrl+C included). After long uptimes free memory is often too fragmented for
2 MB pages; BRSMiner then frees the file cache, defragments memory and tries
again. If that still falls short, reserve them at boot with
`vm.nr_hugepages=1280` in `/etc/sysctl.d/90-hugepages.conf`. Without root, reserve them yourself:
`sudo sysctl -w vm.nr_hugepages=1280`. Running as root also enables the MSR
tweaks (prefetcher tuning) and 1 GB dataset pages. The original register
values are restored on exit.

RandomX hashes are pipelined (`randomx_calculate_hash_first/next/last`). On
Intel hybrid CPUs (P-cores + E-cores) the default thread count is every
logical CPU, because the L3-per-thread rule underestimates them. On an
i9-14900F without root this gives about 9.85 kH/s with 32 threads.

## Algorithms

`--list-algorithms` prints all 69 algorithm names from the spec. The fee
column is 0.00% for every one. These are mineable in this build:

| Algorithm | Family | Parameters |
|---|---|---|
| `quantus` | QPoW, NVIDIA GPU | Poseidon2/Goldilocks, 512-bit output, Quantus JSON-RPC pools |
| `pearlhash` | Pearl NoisyGEMM, NVIDIA GPU (sm_80+) | int8 tensor-core GEMM, rank 128, 8×16 thread-owned tiles, Pearl "object" pool dialect |
| `randomx` | RandomX (Monero) | rx/0, CryptoNote stratum |
| `verushash` | VerusHash 2.3 / 2.2 (Verus, VRSC) | Haraka512 + VerusCLHash, Zcash-style stratum; CPU (needs AES-NI, PCLMULQDQ and AVX) and NVIDIA GPU |
| `yespower` | yespower 1.0 | N=2048 r=32 |
| `yespowerr16` | yespower 1.0 | N=4096 r=16 |
| `yespowertide` | yespower 1.0 | N=2048 r=8 |
| `yespowersugar` | yespower 1.0 | N=2048 r=32, Sugarchain personalization |
| `yespowerurx` | yespower 1.0 | N=2048 r=32, "UraniumX" |
| `yespowerltncg` | yespower 1.0 | N=2048 r=32, "LTNCGYES" |
| `yespoweradvc` | yespower 1.0 | N=2048 r=32, "Let the quest begin" |
| `cpupower` | yespower 1.0 | N=2048 r=32, CPUchain personalization |
| `yescrypt` | yescrypt 0.5 | N=2048 r=8 |
| `yescryptr8` | yescrypt 0.5 | N=2048 r=8 |
| `yescryptr16` | yescrypt 0.5 | N=4096 r=16 |
| `yescryptr32` | yescrypt 0.5 | N=4096 r=32, "WaviBanana" |

The hash cores are checked against the reference test vectors (`--self-test`).
That covers the GPU kernels too: on every CUDA device, each kernel's results
are compared against the CPU implementation.
The per-coin parameters (N, r, personalization) come from the coins' public
sources. They have been tested against a local mock pool, not yet against each
coin's live network. If a pool rejects every share for one of these coins,
check that coin's parameters first.

Everything else in the list is accepted by the parser. Selecting it gives a
clear "not implemented in this build" error.

## Verus (`verushash`)

VerusHash 2.3 became mandatory on Verus mainnet on 2026-12-04 (VerusCoin
v1.3.0). It adds a mixing step to every CLHash round and applies to jobs whose
solution version is 9 or higher. BRSMiner reads the version from each job and
uses 2.3 or 2.2 to match, so no option is needed.

The reference Haraka and VerusCLHash code comes from VerusCoin/nheqminer
(MIT / Apache-2.0), and the 2.3 round step comes from VerusCoin v1.3.0
`src/crypto/verus_clhash.cpp`. BRSMiner adds the hashing sponge, key generation
and mining loop. `--self-test` hashes two real Verus mainnet blocks, 4282802
(2.2) and 4353580 (2.3), and checks that each reproduces its block hash. The
2.3 block is also hashed through the mining path. During development, six
2.2-era mainnet proof-of-work blocks were checked this way, and each also met
its own `nBits` target. For 2.3, six mined blocks between heights 4351500 and
4353585 matched their block hashes, and none of them matched under 2.2.

Current Verus blocks (solution version ≥ 7 with PBaaS headers) are hashed in
canonical form:
- `hashPrevBlock`, `hashMerkleRoot`, `hashFinalSaplingRoot`, `nBits`,
  `nNonce` and the solution's two MMR roots are zeroed before hashing.
- The miner's work lives in the last 15 bytes of the solution: header nonce
  bytes 0–6, header nonce bytes 20–23, then a 32-bit counter.

Each CPU thread and each GPU uses its own header nonce bytes, so none of them
repeat another's work.

Pools: Zcash-style stratum (`mining.subscribe` → extranonce,
`mining.set_target`, `mining.notify` with a 1344-byte solution template,
`mining.submit [user, job, time, nonce, solution]`).

Measured on an i9-14900F: about 33 MH/s with all 32 threads for the first
~28 s, then about 27 MH/s once the CPU's 65 W long-term power limit (PL1)
applies.

### Verus on NVIDIA GPUs

- `-a verushash` mines on the CPU and every CUDA GPU together, over one pool
  connection. Without a usable GPU (no CUDA, none found, or `--disable-gpu`)
  it mines on the CPU only and says so.
- `-ac verushash` mines on the CPU only, and `-ag verushash` on the GPUs only.

Measured on an RTX 4080 SUPER at its 190 W power limit, VerusHash 2.3:

| Setup | Hashrate |
|---|---|
| GPU alone (`-ag`) | 54 MH/s (about 0.29 MH/s per watt) |
| CPU + GPU (`-a`) | 81.6 MH/s (CPU 27.4 + GPU 54.1) |

The CPU hashrate doesn't drop when the GPU runs: the GPU's host thread sleeps
while the kernel runs.

VerusHash is designed to favour CPUs, which makes the GPU kernel
(`src/gpu/cuda/Verus.cu`) different from a typical one:
- The GPU has no carry-less multiply or AES instructions. The kernel emulates
  them: carry-less multiply with 32-bit integer multiplies on operands
  split 4 bits apart, so no carry reaches a kept bit; AES with T-tables in
  shared memory (`src/gpu/cuda/VerusCore.h`).
- Each hash rewrites up to 64 entries of an 8.8 KB key. Each block keeps the
  job's key once in shared memory. Each thread keeps a bitmap of the entries
  it wrote, and its written values in global memory.
- Each round runs one of 8 code paths chosen by the data, so the threads of a
  warp normally disagree. The kernel's CLHash is arranged so that five round
  types share one code path and the three looping types share another. That
  made it about 20% faster than a direct port.
- At 190 W the card is power-limited, not compute-limited, so throughput
  follows energy per hash.

Correctness checks:
- `tests/verus_core_test.cpp` checks the portable code on the CPU against the
  SSE implementation: one million hashes each for 2.2 and 2.3, plus each
  emulated instruction.
- `--self-test` compares every GPU candidate with the CPU, for 2.2 and 2.3.
- While mining, the CPU rechecks every GPU result before submitting it, and
  warns if one ever fails the check.

## GPU mining (NVIDIA)

GPU algorithms run on every CUDA device unless you pick devices with
`--gpu-id 0,1`. `--list-devices` shows the ids, along with each card's live
temperature and power draw.

**Quantus (`quantus`):**
- QPoW is `Poseidon2(header ‖ nonce64)`, squeezed twice. It is ported from
  the chain's `qp-poseidon-core` 3.1.0 and matches 500 vectors generated with
  the official crate.
- The kernel precomputes the midstate (header plus the pool's extranonce and
  a per-GPU salt). Field arithmetic uses PTX carry chains, and only the first
  64 bits of each hash decide candidates. The CPU re-checks every candidate
  before it is submitted.
- Pools: the Quantus JSON-RPC dialect (`login` / `job` / `submit`, 64-byte
  nonces), as used by Kryptex, Suprnova and others. Pools that only speak
  QUIC are not supported.

**Pearl (`pearlhash`):**
- The proof-of-useful-work scheme is noised int8 matrix multiplication. It is
  ported from Pearl's reference `zk-pow` and `pearl-blake3` (ISC).
- A and B are constant matrices (every entry 64, the top of the range the
  verifier accepts), so the GPU multiplies only Pearl's own noise on top of a
  constant. Low-entropy operands draw less power, which is worth about 7% at a
  fixed power limit. Shares are unaffected: the commitment and noise seeds
  still come from the Merkle roots.
- Per job, B (the large matrix) is committed to and noised once and stays on
  the GPU.
- Each round:
  1. The CPU changes an 8-byte round counter at the start of A, re-hashes only
     that Merkle chunk's path, and derives the new noise seeds and A noise
     factors. This runs while the GPU is still busy with the previous round,
     and only the changed bytes are uploaded.
  2. The GPU adds the noise and runs a CUTLASS-based int8 tensor-core GEMM
     (256×128×64 block tiles, 3 stages, whole-slice L2 grouping). Every 128
     steps along K, each thread folds the 8×16 accumulator tile it owns into
     a 16-word jackpot. It then hashes each jackpot with keyed BLAKE3 and
     checks it against the share bound.
- On a hit, the CPU recomputes the tile, builds the BLAKE3 Merkle
  multi-proofs and submits a bincode `PlainProof`.
- Pools: the "object" dialect (`mining.notify {header, target, cert_version}`
  / `mining.submit {plain_proof}`), used by HeroMiners, Kryptex, LuckyPool
  and k1pool. AlphaPool and Hashmonkeys use a different dialect with a
  challenge handshake, which is not supported.
- Matrix sizes default to m = 32768 (A, per round), n = 131072 (B, per job),
  k = 4096. Change them with
  `--gpu-extra-config pearl:m=...:n=...` if a pool requires specific shapes.
- Needs about 1.5 GB of GPU memory and about 1 GB of RAM. It uses up to 16 CPU
  threads for round preparation.

**Measured on an RTX 4080 SUPER capped at 190 W:**

| Algorithm | Hashrate | Efficiency |
|---|---|---|
| Quantus | ≈ 260 MH/s | ≈ 1.4 MH/s/W |
| Pearl | ≈ 122 TH/s (pool units = int8 multiply-accumulates per second) | ≈ 0.65 TH/s/W |

Pearl searches run one at a time by default. `--gpu-extra-config
pearl:queue=N` keeps N queued on the GPU; with RandomX on every CPU thread that
measured no faster (1: 127.2, 2: 126.6, 3: 125.2, 6: 125.0 TH/s).

Both are power-limited. A higher power limit, e.g. `--gpu-plimit0 320` as
root, gives more hashrate.

**Monitoring and control:**
- Temperature, fan and power are read through NVML (loaded at runtime).
  `--gpu-off-temperature` pauses a card until it is 5 °C cooler.
  `--shutdown-temperature` powers the machine off.
- Overclocking via NVML (needs root): `--gpu-plimit0`, `--gpu-cclock0`,
  `--gpu-mclock0`, `--gpu-coffset0`, `--gpu-moffset0`, `--gpu-fan0`.
  Values are per GPU, comma-separated in `--gpu-id` order. Everything
  BRSMiner changes is restored to its previous value on exit.

**Pearl clock offset tuning (`--pearl-tune`):** under a power limit, two
offsets decide how much work the card does per watt:
- **Core:** a positive core offset raises the clock at every voltage.
- **Memory:** Pearl barely uses VRAM, so a lower memory clock leaves more of
  the power limit to the core.

The tuner finds both for you. It needs root but no pool:

```bash
sudo ./build/brsminer --pearl-tune --gpu-plimit0 190
```

- **Warm-up:** 3 minutes of mining first, because a cold GPU clocks higher and
  would make the first steps look faster.
- **Baseline:** when the GPU already has offsets (e.g. from LACT), they're
  measured first so the result shows the real gain. If they turn out at least
  as fast as the tuned result, the tuner tells you to keep them. If another program changes
  the offsets during a step, the tuner stops instead of reporting misleading
  numbers.
- **Memory first:** with the core at offset 0, memory offsets go from 0
  downward in 500 MHz steps (`--pearl-tune-mem-step`, 0 leaves memory alone)
  to -2000 MHz (`--pearl-tune-mem-min`).
- **Then the core:** with the chosen memory offset, core offsets go from 0
  upward in 25 MHz steps (`--pearl-tune-step`) to +400 MHz
  (`--pearl-tune-max`). That way the core is tested in its final conditions.
- **Each step** lasts 90 s (`--pearl-tune-time`). It mines a synthetic Pearl
  job, checks every hit the GPU reports on the CPU, and runs the kernel-vs-CPU
  test before and after.
- **Crash isolation:** each step runs in its own worker process. A GPU fault or
  hang at a bad offset ends that step, not the tuner.
- **When a step fails** (GPU error, wrong result, hang): the offsets go back
  and that sweep stops. A sweep also stops after 3 steps with no gain, or when
  the GPU reaches 87 °C (`--gpu-off-temperature`).
- **Choice:** for each clock, at least one step back from the last stable
  offset, and the smallest change from 0 within 0.3% of the best rate. The
  result is confirmed with a run twice as long. If that fails, the core steps
  down, then memory falls back to 0.
- **Result:** the tuner prints the command line to mine with, e.g.
  `--gpu-plimit0 190 --gpu-coffset0 150 --gpu-moffset0 -1000`, then restores
  the original offsets and power limit. Ctrl+C at any point also restores them.

## Command line

The interface follows the spec (§5–§11):

* **Parameter order matters.** Every pool option binds to the `--algorithm`
  declared before it. `;` separates algorithms, `,` separates failover pools,
  and `--password` uses `!` between pools (escape with `#;` and `#!`).
* All TIME values are in seconds.
* Use either `--algorithm`, or `--algorithm-cpu`/`--algorithm-gpu`, not both.

```sh
# Failover pools + per-pool TLS
-a yespower -o main.pool:6234,backup.pool:6234 -u WALLET --tls true,false --give-up-limit 3

# Periodic mining: mine the second coin whenever the first has no job
-ac randomx -o xmr.pool:3333 -u XMR_WALLET -ac yespower -o yp.pool:6234 -u YP_WALLET

# Two coins at once, split CPU (each block with --cpu-threads gets its own threads)
-a randomx -o xmr.pool:3333 -u XMR_WALLET -t 16 -a yespowerr16 -o ytn.pool:6234 -u YTN_WALLET -t 8
```

Run `./build/brsminer --help` for the full option list. Implemented option groups:

* **Pools:** `--pool --wallet --worker --password --tls --nicehash --keepalive
  --send-stales --job-timeout --diff-factor --esm`. `stratum+ssl://` and
  `stratum+tcp://` prefixes are accepted.
* **Reliability:** `--give-up-limit --retry-time --main-pool-reconnect
  --max-rejected-shares --enable-restart-on-rejected --max-no-submit-responses
  --max-no-share-sent --disable-worker-watchdog --forced-shutdown
  --disable-extranonce-subscribe`.
* **Network privacy:** `--proxy [user:pass@]ip:port` (SOCKS5; the proxy
  resolves the pool hostname) and `--dns-over-https 0..3` (0 Cloudflare,
  1 Google, 2 Quad9, 3 AdGuard; certificates are verified).
* **CPU:** `--cpu-threads --cpu-threads-percent --cpu-threads-reduce
  --cpu-threads-intensity --cpu-threads-priority --cpu-affinity
  --cpu-numa-bind --disable-auto-affinity --disable-huge-pages
  --randomx-use-1gb-pages --disable-msr-tweaks --force-msr-tweaks
  --msr-use-preset --msr-use-tweaks`.
* **General:** `--setup --list-algorithms --list-devices --log-file
  --log-file-mode --extended-log --background --miner-priority
  --set-console-title --startup-script --shutdown-temperature
  --gpu-sensors-disable`.

### Statistics API

`--api-enable` serves JSON at `http://127.0.0.1:21550/` and a dashboard at
`/stats`. The port is set with `--api-port`. The API binds to 127.0.0.1 by
default. Use `--api-host 0.0.0.0` to expose it to your rig-management OS. The
optional secret URLs `--api-miner-restart-url`, `--api-rig-restart-url` and
`--api-rig-shutdown-url` restart the miner or reboot/shut down the machine
(the last two need root).

## Differences from the reference spec

* **No developer fee.** The reference charges 0.65%–3.00% per algorithm.
  BRSMiner never mines for anyone but you.
* **GPU mining is NVIDIA-only, for Quantus and Pearl.** AMD and Intel GPUs
  are listed by `--list-devices` (via OpenCL) but not mined. The other
  GPU-only algorithms in the spec are not implemented.
* **No anti-debugging or anti-sandbox code.** BRSMiner is plain open code. It
  runs fine under a debugger, in containers, and in network namespaces.
* **Additions:** `--api-host`, `--self-test`.

## Testing

`tests/mock_pool.py` is a local pool for both stratum dialects. It rebuilds
every submitted share on its own (coinbase, merkle root, header, nonce) and
checks it with the reference yespower/RandomX code:

```sh
cmake --build build --target brs_testhash
python3 tests/mock_pool.py --mode btc --algo yespower --port 3333 --diff 0.05 &
./build/brsminer -a yespower -o 127.0.0.1:3333 -u test

python3 tests/mock_pool.py --mode cn --port 3334 --diff 5000 &
./build/brsminer -a randomx -o 127.0.0.1:3334 -u test

python3 tests/mock_pool.py --mode verus --port 3337 --diff 2000000 &
./build/brsminer -a verushash -o 127.0.0.1:3337 -u test

python3 tests/mock_pool.py --mode quantus --port 3335 --diff 400000000 &
./build/brsminer -a quantus -o 127.0.0.1:3335 -u test

BRS_PEARLCHECK=/path/to/pearlcheck python3 tests/mock_pool.py --mode pearl --port 3336 --diff 65536 &
./build/brsminer -a pearlhash -o 127.0.0.1:3336 -u test
```

**Independent verification used during development:**
- Quantus: `BRS_QPOW_LIB` can point the mock pool at a library built from
  the official `qp-poseidon-core` crate.
- Pearl: the mock pool runs a small wrapper (`pearlcheck`) around Pearl's own
  `verify_plain_proof`. That is the same check pools run, using the share
  target as `nbits_override`.

## Third-party code

* `third_party/randomx`: RandomX 1.2.1, BSD-3-Clause, with a small patch in
  `src/virtual_memory.c` for 1 GB pages
* `third_party/yespower`: yespower 1.0.1, permissive (Openwall)
* `third_party/nlohmann`: nlohmann/json 3.11.3, MIT
* `third_party/blake3`: official BLAKE3 C implementation 1.8.2, CC0 / Apache-2.0
* `src/pearl/`: port of Pearl's `zk-pow` and `pearl-blake3` mining and proof
  code (ISC, Pearl Research Labs)
* `src/hash/Poseidon2.h`: round constants from `qp-poseidon-core` (MIT-0,
  Quantus Network)
* `third_party/verus`: Haraka (MIT, kste) and the VerusHash 2.2 / 2.3 CLHash core
  (MIT / Apache-2.0, The Verus Developers; CLHash by Lemire and Kaser),
  from VerusCoin/nheqminer
* `third_party/cutlass`: NVIDIA CUTLASS 3.5.1 headers, BSD-3-Clause.
  `src/gpu/cuda/pearl_mma_multistage.h` is a modified copy of its
  `mma_multistage.h` that adds Pearl's per-chunk jackpot fold

Only mine on hardware you own or are authorized to use.
