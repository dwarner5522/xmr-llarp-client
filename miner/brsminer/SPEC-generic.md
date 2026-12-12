# Multi-Algorithm Cryptocurrency Miner — Specification

A rule-by-rule specification of the features of a closed-source, multi-algorithm
CPU/GPU cryptocurrency miner distributed as a single Linux executable.

Each rule is tagged with the source of the claim so you can tell direct binary
evidence from documentation:

- **[BIN]** — observed directly from the binary (ELF headers, sections,
  symbols, strings).
- **[RUN]** — observed from executing the binary on a test host.
- **[DOC]** — stated by the vendor's published documentation for the matching
  release; not independently reproducible because the feature strings are
  encrypted inside the binary (see §4).

---

## 1. Identity & provenance

| Fact | Value | Source |
|------|-------|--------|
| Size | ~21 MB | [BIN] |
| Product | Multi-algorithm cryptocurrency miner | [DOC] |
| Licensing | Proprietary, all rights reserved | [DOC] |
| Version | Inferred from build date matching a published release | [DOC] |

> Version note: the binary carries **no cleartext version string** [BIN], so
> the version is inferred from a build-date match, not read from the file. For
> certainty, compare the file's hash against the official release archive.

---

## 2. Binary facts (observed statically) [BIN]

- **Format:** ELF 64-bit LSB, PIE (position-independent executable), x86-64,
  dynamically linked, **not stripped** (symbol tables present).
- **Interpreter:** the standard 64-bit Linux dynamic loader.
- **Min kernel:** Linux 3.2.0.
- **Linked libraries (NEEDED):** only the standard C runtime set (pthread, dl,
  rt, math, libc, loader). No GPU runtime library is linked at load time; GPU
  libraries are resolved at runtime via `dlopen`/`dlsym` (both imported).
- **Hardening flags:** `BIND_NOW`, `FLAGS_1 = NOW PIE`. **`GNU_STACK` is `RWE`**
  (readable/writable/**executable** stack) — the miner generates/executes code
  at runtime.
- **Embedded GPU device code:** a dedicated section holds precompiled GPU
  kernels in a vendor fat-binary format, so at least one GPU backend's kernels
  are compiled into the executable.
- **Self-modifying / packed layout:** the section table is unusual — multiple
  separate `.text` and `.bss` segments, a very large `.bss` (one `NOBITS`
  region of ≈ 74 MB reserved), and executable `.bss` sections. The on-disk
  code/data for the miner's features is **encrypted/compressed**; it is
  decrypted into memory at startup.
- **Imported libc surface of interest:** networking (`socket`, `connect`,
  `bind`, `listen`, `sendmsg`, `recvmsg`, `socketpair`), process control
  (`fork`, `kill`, `waitpid`, `getpid`, `getppid`), dynamic loading
  (`dlopen`, `dlsym`, `dlvsym`, `dladdr`), filesystem watching
  (`inotify_init`, `inotify_add_watch`, `inotify_rm_watch`), memory mapping
  (`mmap`, `mprotect`, `munmap`), thread affinity
  (`pthread_setaffinity_np`, `pthread_getaffinity_np`), and `syslog`.

**Consequence for this document:** because the feature code and all
user-facing strings (option names, algorithm names, help text, error text) are
encrypted on disk, they cannot be read out of the file statically. The CLI,
algorithm, and behavior rules in §5–§13 are therefore sourced from published
documentation and tagged **[DOC]**.

---

## 3. Runtime requirements

- **OS/arch:** 64-bit Linux on x86-64. [BIN]
- **CPU:** mining requires a modern x86-64 CPU; MSR tweaks (§8) target
  vendor-specific register layouts. [DOC]
- **GPU (optional):** discrete and integrated GPUs from multiple vendors via
  their runtime drivers, loaded dynamically. [DOC] At least one GPU backend is
  compiled in as embedded device code. [BIN]
- The miner reads `/proc/self/status` and `/etc/ld.so.cache` at startup. [RUN]

---

## 4. Observed runtime / anti-analysis behavior [RUN]

- **Anti-debug (ptrace detection):** when run with a tracer attached, the
  process reads `/proc/self/status`, inspects the `TracerPid:` field, and
  **dumps core / aborts** rather than continuing. A non-zero `TracerPid` is
  treated as a fatal condition.
- **Environment self-check with refusal codes:** when launched inside a
  restricted container/namespace sandbox (e.g. with the network or user
  namespace unshared), the miner prints:

  ```
  Runtime diagnostic code: F03
  Runtime diagnostic code: S02
  Unsupported runtime environment.
  ```

  and exits with a non-zero status. These strings are **not** in the static
  image — they are produced from the decrypted runtime image, confirming the
  on-disk packing. The check rejects at least unshared network namespaces and
  user-namespace-based sandboxes. (It therefore resists both debugging and
  isolated sandboxing — run it only in an environment you trust.)
- **Process identity:** the process keeps a fixed product name, readable from
  the `/proc/self/status` `Name:` field.

> Implication: the binary is self-protecting. A faithful read of its internal
> feature strings would require defeating these protections, which was out of
> scope; §5–§13 rely on the published documentation instead.

---

## 5. Invocation model [DOC]

- Configuration can be built interactively with `--setup`, or supplied entirely
  as command-line parameters (the method used by rig-management operating
  systems' "custom miner" integrations).
- **Parameter order matters** for mixed and multi-algorithm setups: pool/wallet
  parameters bind, in order, to the algorithm blocks declared before them.
- **Separator conventions:**
  - Separate multiple **algorithms** with `;`.
  - Separate multiple **values inside one algorithm** with `,`.
  - `--password` uses `;` and `!` as separators; escape them with `#;` and `#!`.
  - Exact per-parameter separators are listed in §6 (they are not uniform).
- **TIME values are always in SECONDS.**
- Use **either** `--algorithm` **or** the pair `--algorithm-gpu` /
  `--algorithm-cpu` — not both styles together.
- To apply per-GPU values (OC or any per-GPU setting), you must enumerate the
  GPUs with `--gpu-id`; positional values then map to that id list.

---

## 6. Command-line reference [DOC]

"sep `X`" = multi-value separator. `<vendor>` stands for a GPU vendor
identifier; one flag exists per supported vendor.

### 6.1 Generic parameters

| Parameter | Argument | Rule / default |
|-----------|----------|----------------|
| `--algorithm` (`-a`) | value | Algorithm(s) to use; sep `;`. |
| `--algorithm-gpu` (`-ag`) | value | GPU-only algorithm(s); sep `;`. |
| `--algorithm-cpu` (`-ac`) | value | CPU-only algorithm(s); sep `;`. |
| `--api-enable` | — | Enable statistics API. |
| `--api-port` | value | Port for statistics API. Default **21550**. |
| `--api-rig-name` | value | Rig identifier name in the statistics API. |
| `--autotune-no-load` | — | Disable automatic save/load of GPU autotune results. |
| `--autolykos2-preload` | — | If GPU has enough memory, preload next dataset. |
| `--background` | — | Run miner in background, no console window. |
| `--busy-wait-recheck` | value | Some GPU backends: busy-wait recheck per algorithm; sep `;`; min 0.01, max 0.99. |
| `--disable-cpu` | — | Disable CPU mining. |
| `--disable-gpu` | — | Disable all GPU mining. |
| `--disable-gpu-<vendor>` | — | Disable GPU mining for one vendor. |
| `--enable-igpu` | — | Enable integrated-GPU mining (disabled by default). |
| `--disable-gpu-dual-kernels` | — | Disable optimised dual kernels. |
| `--disable-extranonce-subscribe` | — | Don't send `mining.extranonce.subscribe` to pool. |
| `--disable-worker-watchdog` | — | Disable crash detection. |
| `--dns-over-https` | value | Select one of four built-in DNS-over-HTTPS providers (0–3). |
| `--enable-restart-on-rejected` | — | Auto-restart on too many rejected shares (count via `--max-rejected-shares`). |
| `--enable-workers-ramp-up` | — | Enable GPU workers slow start. |
| `--extended-log` | — | More informative logging. |
| `--forced-shutdown` | — | Never try to free resources on restart/shutdown. |
| `--give-up-limit` | value | Connection attempts to a pool before switching to the next pool. |
| `--gpu-errors-alert` | value | Notify when validation errors on any GPU reach this value. Default 0 (disabled). |
| `--gpu-sensors-disable` | — | Disable reading of GPU sensors. |
| `--list-algorithms` | — | List available algorithms and exit. |
| `--list-devices` | — | List available GPU devices and exit. |
| `--log-file` | filename | Enable logging to file. |
| `--log-file-mode` | value | 0 truncate (default), 1 append, 2 timestamped new file each start. |
| `--main-pool-reconnect` | value | How often to retry the main pool. Default 10 min, min 2 min. (TIME) |
| `--max-no-submit-responses` | value | Max unanswered submits before reconnect. Default 10. |
| `--max-no-share-sent` | value | If no share accepted for this time, restart miner. Default 0 (disabled). (TIME) |
| `--max-rejected-shares` | value | Max rejected shares per connection. Default 15 when `--enable-restart-on-rejected` is set. |
| `--miner-priority` | value | Main process priority 1–5 (5 highest). Default 3 (normal). |
| `--proxy` | value | SOCKS5 proxy: `ip:port` or `user:password@ip:port`. |
| `--randomx-use-1gb-pages` | — | Allocate 1 GB pages. |
| `--reboot-script-gpu-watchdog` | filename | On GPU failure, run this script instead of built-in restart. |
| `--retry-time` | value | Wait before reconnecting to a pool. (TIME) |
| `--set-compute-mode` | — | Set supported GPUs to compute mode & disable multi-GPU linking (run as admin). |
| `--set-console-title` | value | Set custom miner console window title. |
| `--setup` | — | Interactive mode to create a basic configuration. |
| `--startup-script` | filename | Run custom script on miner start (clocks, voltage, etc.). |
| `--shutdown-temperature` | value | If reached on any GPU, miner shuts down the system. |
| `--verthash-dat-path` | value | `verthash.dat` location if not default. |

### 6.2 CPU parameters

| Parameter | Argument | Rule / default |
|-----------|----------|----------------|
| `--cpu-threads` (`-t`) | value | Number of CPU mining threads; sep `;`. |
| `--cpu-threads-percent` | value | CPU threads percentage hint 1–100; sep `;`. |
| `--cpu-threads-intensity` | value | Hashes per worker thread: 1, 2 or 4. Default 1; sep `,`. |
| `--cpu-threads-priority` | value | Worker thread priority 1–5 (5 highest). Default 2; sep `;`. |
| `--cpu-threads-reduce` | value | Reduce CPU thread count by this. Default 0; sep `;`. |
| `--cpu-affinity` | value | Thread affinity bitmask, hex or decimal; sep `;`. |
| `--cpu-numa-bind` | value | Force-bind CPU workers to a specific NUMA node; sep `;`. |
| `--disable-auto-affinity` | — | Disable auto affinity setup. |
| `--disable-huge-pages` | — | Disable huge pages. |
| `--disable-msr-tweaks` | — | Disable MSR tweaks (enabled by default). |
| `--force-msr-tweaks` | — | Force usage of MSR tweaks. |
| `--msr-use-preset` | value | MSR preset 0–3 (see §8). |
| `--msr-use-tweaks` | value | MSR tweak set 0–4 (availability depends on CPU vendor; see §8). |
| `--disable-numa-binding` | — | Disable auto binding to NUMA node(s). |

### 6.3 GPU parameters

| Parameter | Argument | Rule / default |
|-----------|----------|----------------|
| `--gpu-id` | value | GPU id(s) from `--list-devices`; sep `,`. |
| `--gpu-intensity` | value | Intensity 0–31; >31 treated as raw intensity; sep `,`. |
| `--gpu-extra-config` | value | Extra config for some algorithms; sep `,`. |
| `--gpu-off-temperature` | value | GPU turn-off temperature; sep `,`. |
| `--gpu-table-slow-build` | — | Build DAG/datatable slower (helps if GPUs crash during build). |
| `--gpu-dual-max-loss` | value | Allowed A0 hashrate loss in dual auto-tune, percent 1–95. |
| `--gpu-disable-interleaving` | — | Disable thread interleaving when >2 threads/GPU. |

### 6.4 GPU overclock (OC) parameters

A0 = algorithm-slot 0, A1 = algorithm-slot 1 (second algorithm in dual mining).
Clock/offset/fan/plimit value lists use sep `,`. Direct clock/power/fan control
is available only on GPU backends whose driver exposes it; other backends use
the OC scripts.

| Parameter | Rule |
|-----------|------|
| `--gpu-disable-oc` | Disable OC functionality. |
| `--gpu-reset-oc` | Reset default OC values on miner start. |
| `--gpu-cclock0` / `--gpu-cclock1` | A0/A1 fixed core clock (MHz). |
| `--gpu-mclock0` / `--gpu-mclock1` | A0/A1 fixed memory clock (MHz). |
| `--gpu-coffset0` / `--gpu-coffset1` | A0/A1 core clock offset (MHz). |
| `--gpu-moffset0` / `--gpu-moffset1` | A0/A1 memory clock offset (MHz). |
| `--gpu-plimit0` / `--gpu-plimit1` | A0/A1 power limit (W). |
| `--gpu-fan0` / `--gpu-fan1` | A0/A1 fan speed (%). |
| `--a0-oc-script` | Run script when algorithm 0 becomes active (set OC). |
| `--a1-oc-script` | Run script when algorithm 1 becomes active (set OC). |
| `--oc-coffset-delayed` | Apply cclock and coffset delayed. |
| `--oc-delay` | Delay (s) after A0/A1 OC applied. Default 3, max 120. |

### 6.5 Pool parameters

| Parameter | Argument | Rule |
|-----------|----------|------|
| `--pool` (`-o`) | value | Pool `address:port`; sep `,`. |
| `--wallet` (`-u`) | value | User wallet address; sep `,`. |
| `--worker` | value | Worker name / rig id; sep `,`. |
| `--password` (`-p`) | value | Pool password; sep `;` and `!` (escape with `#;` / `#!`). |
| `--diff-factor` | value | Custom difficulty multiplier; sep `,`. |
| `--tls` | value | Use TLS: `true`/`false`; sep `,`. |
| `--esm` | value | Stratum protocol variant for DAG-based algorithms: 0 getwork/proxy, 1 stratum v1, 2 stratum v1 + marketplace extranonce mode; sep `,`. |
| `--nicehash` | value | Force hashrate-marketplace compatibility mode: `true`/`false`; sep `,`. |
| `--job-timeout` | value | Reconnect if no job for this time (disabled by default); sep `,`. (TIME) |
| `--keepalive` | value | `true`/`false`; not all pools support it; sep `,`. |
| `--send-stales` | value | Send stale shares to pool: `true`/`false`; sep `,`. |

### 6.6 Parameter aliases

`--algorithm`→`-a`, `--algorithm-gpu`→`-ag`, `--algorithm-cpu`→`-ac`,
`--cpu-threads`→`-t`, `--password`→`-p`, `--pool`→`-o`, `--wallet`→`-u`.

---

## 7. Supported algorithms [DOC]

Columns: `C`=CPU, `G1`/`G2`/`G3` = the three supported GPU vendor backends. The
percentage is the **developer fee** (mining time donated to the author) for
that algorithm. Algorithm identifiers are the literal CLI values.

| Dev fee | C | G1 | G2 | G3 | Algorithm |
|--------:|:-:|:-:|:-:|:-:|-----------|
| 0.85% | ● |   |   |   | argon2d_16000 |
| 0.85% | ● | ● |   |   | argon2d_dynamic |
| 3.00% | ● | ● | ● |   | argon2id_exfer |
| 1.00% |   | ● | ● | ● | autolykos2 |
| 2.00% |   | ● | ● | ● | blake3_an |
| 1.00% |   | ● | ● | ● | blake3_decred |
| 0.85% | ● |   |   |   | cpupower |
| 0.85% | ● | ● | ● | ● | cryptonight_gpu |
| 0.85% | ● | ● | ● |   | cryptonight_turtle |
| 0.85% | ● | ● |   |   | curvehash |
| 0.65% |   | ● | ● | ● | etchash |
| 0.65% |   | ● | ● | ● | ethash |
| 0.85% |   | ● | ● | ● | evrprogpow |
| 0.85% |   | ● | ● | ● | firopow |
| 0.85% |   | ● | ● | ● | fishhash |
| 2.00% | ● |   |   |   | flex |
| 0.85% | ● |   |   |   | ghostrider |
| 0.85% |   | ● | ● | ● | heavyhash |
| 0.85% |   | ● | ● | ● | kawpow |
| 0.85% | ● | ● | ● |   | lyra2v2_webchain |
| 0.85% |   | ● | ● | ● | meowpow |
| 0.85% | ● |   |   |   | mike |
| 0.85% | ● |   |   |   | minotaurx |
| 2.00% |   | ● | ● |   | noid |
| 0.85% |   | ● | ● | ● | oggpow |
| 0.85% | ● |   |   |   | panthera |
| 2.00% |   | ● | ● |   | pearlhash |
| 0.85% |   | ● | ● | ● | phihash |
| 0.85% |   | ● | ● | ● | progpow_epic |
| 0.85% |   | ● | ● | ● | progpow_zano |
| 1.50% |   | ● | ● | ● | qhash |
| 2.00% |   | ● | ● | ● | quantus |
| 1.00% | ● |   |   |   | randomalpha |
| 0.85% | ● |   |   |   | randomarq |
| 0.85% | ● |   |   |   | randomc64 |
| 0.85% | ● |   |   |   | randomdrgx |
| 0.85% | ● |   |   |   | randomepic |
| 0.85% | ● |   |   |   | randomjuno |
| 0.85% | ● |   |   |   | randompcn |
| 0.85% | ● |   |   |   | randomscash |
| 0.85% | ● |   |   |   | randomsnap |
| 0.85% | ● |   |   |   | randomvirel |
| 0.85% | ● |   |   |   | randomx |
| 1.00% | ● |   |   |   | randomy |
| 0.85% | ● |   |   |   | randomyada |
| 0.85% | ● |   |   |   | randomzqvx |
| 1.00% | ● |   |   |   | rinhash |
| 1.00% |   | ● | ● | ● | sha256d_csd |
| 1.00% |   | ● | ● | ● | sha3t |
| 1.00% |   | ● | ● | ● | verthash |
| 0.85% | ● |   |   |   | verushash |
| 1.50% | ● | ● | ● | ● | xelishashv3 |
| 3.00% |   | ● | ● | ● | xhash |
| 0.85% | ● | ● | ● |   | yescrypt |
| 0.85% | ● | ● | ● |   | yescryptr16 |
| 0.85% | ● | ● | ● |   | yescryptr32 |
| 0.85% | ● | ● | ● |   | yescryptr8 |
| 0.85% | ● |   | ● |   | yespower |
| 0.85% | ● |   |   |   | yespower2b |
| 0.85% | ● |   |   |   | yespoweradvc |
| 2.00% | ● |   |   |   | yespowereqpay |
| 0.85% | ● |   |   |   | yespowerinterchained |
| 0.85% | ● |   |   |   | yespowerltncg |
| 0.85% | ● |   |   |   | yespowermgpc |
| 0.85% | ● |   |   |   | yespowermwc |
| 0.85% | ● |   |   |   | yespowerr16 |
| 0.85% | ● |   |   |   | yespowersugar |
| 0.85% | ● |   | ● |   | yespowertide |
| 0.00% | ● |   |   |   | yespowerurx |

- **71 algorithms** total. Dev fees range **0.00%–3.00%**; `yespowerurx` is the
  only fee-free algorithm.

---

## 8. MSR tweaks (CPU tuning) [DOC]

- MSR tweaks are **enabled by default**; disable with `--disable-msr-tweaks`,
  force with `--force-msr-tweaks`.
- `--msr-use-preset 0..3` selects one of predefined register-value presets; if
  not used, a preset is auto-selected.
- `--msr-use-tweaks 0..4` selects which tweak set to apply: one CPU vendor
  supports only set `0`; the other supports sets `0`–`4`.
- Combining `--msr-use-preset` with `--msr-use-tweaks` makes the tweaks use the
  register values from the chosen preset.
- MSR writes require administrative privileges.

---

## 9. Multi-algorithm, dual, mixed, and periodic mining [DOC]

- **Up to 4 different algorithms/coins simultaneously.**
- **Parameter order matters** (§5): each algorithm block consumes the
  pool/wallet/etc. parameters that follow it.

### 9.1 Dual-mineable algorithm pairs

```
fishhash   + qhash
fishhash   + blake3_decred
autolykos2 + qhash
autolykos2 + blake3_decred
autolykos2 + heavyhash
etchash    + blake3_decred
etchash    + heavyhash
ethash     + blake3_decred
ethash     + heavyhash
xhash      + qhash
xhash      + blake3_decred
```

Additionally: `randomepic` + any algorithm, and `progpow_epic` + any algorithm.

### 9.2 Dual mining example

```
--algorithm xhash --pool pool-a --wallet wallet-a \
--algorithm qhash --pool pool-b --wallet wallet-b
```

### 9.3 Mixed CPU/GPU mining example

```
--algorithm-cpu yespower    --pool cpu-pool --wallet cpu-wallet \
--algorithm-gpu xelishashv3 --pool gpu-pool --wallet gpu-wallet
```

### 9.4 Periodic mining (mine a second algo when no job for the first)

```
# CPU: primary coin, fall back to a secondary coin
--algorithm-cpu randomepic --pool primary-pool  --wallet primary-wallet \
--algorithm-cpu randomx    --pool fallback-pool --wallet fallback-wallet

# GPU: primary coin, fall back to a secondary coin
--algorithm-gpu progpow_epic --pool primary-pool  --wallet primary-wallet \
--algorithm-gpu progpow_zano --pool fallback-pool --wallet fallback-wallet
```

---

## 10. Statistics & control API [DOC]

- Enable with `--api-enable`; name the rig with `--api-rig-name`.
- Default port **21550** (`--api-port` to change).
- Two interfaces:
  - **GUI (HTTP):** `http://127.0.0.1:21550/stats`
  - **JSON:** `http://127.0.0.1:21550`
- Remote control URLs (each a unique secret string you define; the matching
  parameter is not in the base parameter list but is API-documented):
  - `--api-rig-restart-url` — visiting it reboots the machine (needs admin).
  - `--api-rig-shutdown-url` — visiting it shuts down the machine (needs admin).
  - `--api-miner-restart-url` — visiting it restarts the miner.
- Networking primitives for the API/stratum client are present in the binary:
  `socket`/`bind`/`listen`/`connect`/`sendmsg`/`recvmsg`. [BIN]

---

## 11. Connection, reliability & watchdog behavior [DOC]

- **Pool failover:** `--give-up-limit` sets attempts before moving to the next
  `--pool`; `--main-pool-reconnect` periodically returns to the primary pool
  (default 10 min, min 2 min); `--retry-time` governs reconnect backoff.
- **Stale/rejected handling:** `--send-stales`, `--max-rejected-shares`,
  `--enable-restart-on-rejected`, `--max-no-submit-responses` (default 10),
  `--max-no-share-sent` (restart if no accepted share for the set time),
  `--job-timeout` (reconnect if no job received).
- **Worker watchdog / crash detection:** on by default; disable with
  `--disable-worker-watchdog`. GPU-failure handling can be delegated to a user
  script via `--reboot-script-gpu-watchdog`.
- **Thermal safety:** `--gpu-off-temperature` (turn off a GPU) and
  `--shutdown-temperature` (shut down the whole system).
- **Transport security / privacy:** per-pool `--tls`; DNS-over-HTTPS via
  `--dns-over-https` (four selectable public resolvers); SOCKS5 `--proxy`.
- **Extranonce:** `--disable-extranonce-subscribe` suppresses
  `mining.extranonce.subscribe`.

---

## 12. Hardware support [DOC]

- **Discrete GPUs** from three vendors, spanning roughly the last six to eight
  hardware generations of each.
- **CPUs:** modern x86-64 processors from either major vendor.
- **Integrated GPUs** are **disabled by default**; enable with `--enable-igpu`.

---

## 13. Licensing & legal [DOC]

- Proprietary; copyright held by the author, all rights reserved.
- Permitted use: **lawful cryptocurrency mining on hardware/systems you own or
  are authorized to use**; the user is responsible for legal, regulatory,
  network-rule, and third-party-terms compliance.
- All embedded/precompiled GPU binaries and machine code are proprietary and
  may be executed **only** as part of an official/authorized release.
- Extracting, copying, modifying, **reverse engineering, decompiling,
  disassembling**, redistributing, sublicensing, selling, publishing, or
  incorporating these binaries into another product without written permission
  is prohibited, except where applicable law provides otherwise. (This matches
  the self-protection behavior observed in §4.)
- Third-party components keep their own licenses.
- Provided "AS IS", no warranty.

---

## 14. Methodology & limitations

- **Static binary analysis** (ELF headers, sections, dynamic table, symbols,
  strings) was performed directly on the file and is tagged **[BIN]**.
- **Runtime behavior** in §4 was observed by executing the file on a test host
  (normal run, sandboxed run, and traced run) and is tagged **[RUN]**.
- The binary is **packed/encrypted**: option names, algorithm names, help text,
  and error strings are not present in cleartext and only exist in the
  runtime-decrypted image. It also actively **resists tracing and sandboxing**
  (§4). Faithfully dumping its decrypted feature strings would require defeating
  those protections and is also restricted by the license (§13); it was not
  done.
- Therefore §5–§13 are sourced from the vendor's **published documentation**
  for the matching release (parameter reference, readme, and examples), tagged
  **[DOC]**. The version match (build date ↔ release date) is strong but
  inferred, not read from the file (§1).
- **To promote any [DOC] rule to a verified fact for this exact binary:** run it
  in a trusted, authorized environment with `--help`, `--list-algorithms`, and
  `--list-devices`, and compare the output against §6–§7 and §12.
