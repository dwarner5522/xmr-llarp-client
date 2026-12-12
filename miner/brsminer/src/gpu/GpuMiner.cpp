#include "gpu/GpuMiner.h"

#include <algorithm>
#include <cstring>
#include <random>

#include "Log.h"
#include "Platform.h"
#include "gpu/CudaBackend.h"
#include "hash/Qpow.h"
#include "hash/VerusHash.h"
#include "hash/VerusWork.h"
#include "pearl/PearlEngine.h"

namespace brs {

namespace {

constexpr int kDefaultBatchMs = 150;

std::vector<std::string> gpuList(const Config& cfg, const char* key) {
    auto it = cfg.gpuOptions.find(key);
    return it == cfg.gpuOptions.end() ? std::vector<std::string>{} : split(it->second, ',');
}

// Positional per-GPU value: the i-th entry, or the only entry for every GPU.
int perGpu(const std::vector<std::string>& list, size_t i, int def) {
    if (list.empty()) return def;
    const std::string& v = list.size() == 1 ? list[0] : (i < list.size() ? list[i] : std::string());
    return v.empty() ? def : std::atoi(v.c_str());
}

double windowRate(const std::deque<std::pair<uint64_t, uint64_t>>& s, int windowSec) {
    if (s.size() < 2) return 0;
    const auto& last = s.back();
    uint64_t cutoff = last.first - uint64_t(windowSec) * 1000;
    auto first = s.front();
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (it->first < cutoff) break;
        first = *it;
    }
    if (last.first <= first.first) return 0;
    return double(last.second - first.second) * 1000.0 / double(last.first - first.first);
}

}  // namespace

// Pearl: every jackpot tile of a small GEMM, GPU hit set vs the CPU reference.
bool pearlKernelSelfTest(int ordinal) {
    const uint32_t m = 256, n = 384;
    pearl::Config cfg;
    cfg.k = 2048;
    std::string err;
    auto gpu = cuda::PearlSearcher::create(ordinal, m, n, cfg.k, cfg.rank, 2, 1, err);
    if (!gpu) {
        log::error("test", "GPU" + std::to_string(ordinal) + " pearl: " + err);
        return false;
    }
    std::mt19937_64 rng(99);
    std::vector<int8_t> a(size_t(m) * cfg.k), bt(size_t(n) * cfg.k);
    for (auto& v : a) v = int8_t(int(rng() % 129) - 64);
    for (auto& v : bt) v = int8_t(int(rng() % 129) - 64);
    pearl::Hash key;
    for (auto& b : key) b = uint8_t(rng());
    pearl::Seeds sd = pearl::commitment(key, pearl::blake3Keyed(a.data(), a.size(), key),
                                        pearl::blake3Keyed(bt.data(), bt.size(), key), m, n, 3);
    std::vector<int8_t> aL(size_t(m) * cfg.rank), bR(size_t(n) * cfg.rank), aN(a.size()), bN(bt.size());
    std::vector<uint32_t> ap(2 * cfg.k), bp(2 * cfg.k);
    pearl::uniformRows(true, sd.aSeed, cfg.rank, 0, m, aL.data());
    pearl::uniformRows(false, sd.bSeed, cfg.rank, 0, n, bR.data());
    pearl::permutation(true, sd.aSeed, cfg.k, cfg.rank, ap.data());
    pearl::permutation(false, sd.bSeed, cfg.k, cfg.rank, bp.data());
    pearl::noiseRows(aL.data(), ap.data(), cfg.k, cfg.rank, m, aN.data());
    pearl::noiseRows(bR.data(), bp.data(), cfg.k, cfg.rank, n, bN.data());
    const pearl::U256 bound = pearl::jackpotBound(0x1e100000, cfg);  // about a quarter of the tiles qualify
    uint8_t boundLE[32];
    for (int i = 0; i < 4; ++i) std::memcpy(boundLE + 8 * i, &bound.w[i], 8);
    std::vector<std::pair<uint32_t, uint32_t>> hits;
    cuda::PearlHostSlot slot = gpu->hostSlot(0);
    std::memcpy(slot.a, a.data(), a.size());
    std::memcpy(slot.aL, aL.data(), aL.size());
    std::memcpy(slot.aPerm, ap.data(), ap.size() * 4);
    if (!gpu->setB(bt.data(), bR.data(), bp.data(), err) || !gpu->stage(0, a.size(), err) ||
        !gpu->search(0, 0, m, sd.aSeed.data(), boundLE, hits, err)) {
        log::error("test", "GPU" + std::to_string(ordinal) + " pearl: " + err);
        return false;
    }
    // Tiles partition the output: per 64x64 block, row offsets 0..7 and column offsets 0,2,4,6.
    std::vector<std::pair<uint32_t, uint32_t>> expect;
    std::vector<int8_t> an(cfg.h() * size_t(cfg.k)), bn(cfg.w() * size_t(cfg.k));
    uint32_t tiles = 0;
    for (uint32_t rb = 0; rb < m; rb += 64)
        for (uint32_t cb = 0; cb < n; cb += 64)
            for (uint32_t g = 0; g < 8; ++g)
                for (uint32_t t = 0; t < 8; t += 2) {
                    const uint32_t tr = rb + g, tc = cb + t;
                    std::vector<uint64_t> rows, cols;
                    for (uint32_t d : cfg.rowPattern) rows.push_back(tr + d);
                    for (uint32_t d : cfg.colPattern) cols.push_back(tc + d);
                    for (size_t i = 0; i < rows.size(); ++i)
                        std::memcpy(&an[i * cfg.k], &aN[rows[i] * cfg.k], cfg.k);
                    for (size_t i = 0; i < cols.size(); ++i)
                        std::memcpy(&bn[i * cfg.k], &bN[cols[i] * cfg.k], cfg.k);
                    uint32_t jp[pearl::kJackpotWords];
                    pearl::tileJackpot(cfg, a.data(), bt.data(), tr, tc, an.data(), bn.data(), jp);
                    pearl::Hash h = pearl::jackpotHash(jp, sd.aSeed);
                    if (pearl::U256::fromLE(h.data()) <= bound) expect.emplace_back(tr, tc);
                    ++tiles;
                }
    std::sort(hits.begin(), hits.end());
    std::sort(expect.begin(), expect.end());
    bool pass = hits == expect;
    log::write(pass ? log::Level::Info : log::Level::Error, "test",
               "GPU" + std::to_string(ordinal) + " pearl kernel vs CPU (" + std::to_string(tiles) + " tiles, " +
                   std::to_string(expect.size()) + " hits) " + (pass ? "OK" : "MISMATCH"));
    return pass;
}

// Verus: every candidate of a few launches (2.2 and 2.3) versus the CPU hasher.
bool verusKernelSelfTest(int ordinal) {
    std::string err;
    auto gpu = cuda::VerusSearcher::create(ordinal, err);
    if (!gpu) {
        log::error("test", "GPU" + std::to_string(ordinal) + " verushash: " + err);
        return false;
    }
    std::mt19937_64 rng(4353580);
    bool pass = true;
    uint64_t total = 0, hits = 0;
    for (int v23 = 0; v23 < 2; ++v23) {
        Bytes data(1487);
        for (auto& b : data) b = uint8_t(rng());
        data[143] = v23 ? 9 : 4;
        verus::Hasher h;
        h.setVersion23(v23);
        h.prepare(data.data(), data.size());
        uint8_t state[64];
        h.exportState(state);
        const uint64_t targetTop = ~0ULL >> 9;  // about 1 in 512 counters
        const uint32_t start = 0xFFFFFFFFu - uint32_t(gpu->launchSize() * 3);
        std::vector<uint32_t> found;
        uint64_t searched = 0;
        if (!gpu->setWork(state, h.key(), v23, targetTop, err) ||
            !gpu->search(start, gpu->launchSize() * 2, found, searched, err)) {
            log::error("test", "GPU" + std::to_string(ordinal) + " verushash: " + err);
            return false;
        }
        std::vector<uint32_t> expect;
        uint8_t full[32];
        for (uint64_t c = start; c < start + searched; ++c) {
            h.mineTop(verus::kCounterOffset, uint32_t(c), full);
            uint64_t top;
            std::memcpy(&top, full + 24, 8);
            if (top <= targetTop) expect.push_back(uint32_t(c));
        }
        std::sort(found.begin(), found.end());
        pass = pass && found == expect;
        total += searched;
        hits += expect.size();
    }
    log::write(pass ? log::Level::Info : log::Level::Error, "test",
               "GPU" + std::to_string(ordinal) + " verushash 2.2 + 2.3 kernel vs CPU (" + std::to_string(total) +
                   " nonces, " + std::to_string(hits) + " hits) " + (pass ? "OK" : "MISMATCH"));
    return pass;
}

bool gpuSelfTest() {
    std::string err;
    auto devs = cuda::devices(err);
    if (devs.empty()) {
        log::info("test", "GPU self-test skipped: " + (err.empty() ? std::string("no CUDA device") : err));
        return true;
    }
    bool ok = true;
    for (const auto& d : devs) {
        auto searcher = cuda::QuantusSearcher::create(d.ordinal, err);
        if (!searcher) {
            log::error("test", "GPU" + std::to_string(d.ordinal) + ": " + err);
            ok = false;
            continue;
        }
        std::mt19937_64 rng(12345);
        uint8_t header[32], nonce[64] = {0};
        for (auto& b : header) b = uint8_t(rng());
        for (int i = 0; i < 32; ++i) nonce[i] = uint8_t(rng());
        uint64_t mid[12];
        qpow::midstate(header, nonce, mid);
        const uint64_t target0 = ~0ULL >> 9;  // ~1 in 512 nonces is a candidate
        searcher->setWork(mid, target0);
        std::vector<uint64_t> found;
        uint64_t searched = 0;
        const uint64_t start = 0xABCDEF0000000000ULL;
        if (!searcher->search(start, searcher->launchSize(), found, searched, err)) {
            log::error("test", "GPU" + std::to_string(d.ordinal) + ": " + err);
            ok = false;
            continue;
        }
        std::vector<uint64_t> expect;
        for (uint64_t c = start; c < start + searched; ++c) {
            for (int b = 0; b < 8; ++b) nonce[56 + b] = uint8_t(c >> (56 - 8 * b));
            uint8_t h[64];
            qpow::hash(header, nonce, h);
            uint64_t w0 = 0;
            for (int b = 0; b < 8; ++b) w0 = (w0 << 8) | h[b];
            if (w0 <= target0) expect.push_back(c);
        }
        std::sort(found.begin(), found.end());
        bool pass = found == expect;
        ok = ok && pass;
        log::write(pass ? log::Level::Info : log::Level::Error, "test",
                   "GPU" + std::to_string(d.ordinal) + " quantus kernel vs CPU (" + std::to_string(searched) +
                       " nonces, " + std::to_string(expect.size()) + " hits) " + (pass ? "OK" : "MISMATCH"));
        ok = pearlKernelSelfTest(d.ordinal) && ok;
        ok = verusKernelSelfTest(d.ordinal) && ok;
    }
    return ok;
}

bool blockUsesGpu(const AlgoBlock& b) { return b.algo->gpuMineable() && b.device != Device::Cpu; }

GpuMiner::GpuMiner(const Config& cfg, std::vector<PoolManager*> pools, std::atomic<uint64_t>& jobVersion)
    : cfg_(cfg), pools_(std::move(pools)), jobVersion_(jobVersion) {}

GpuMiner::~GpuMiner() { stop(); }

bool GpuMiner::start(std::string& err) {
    for (const auto& b : cfg_.blocks)
        if (blockUsesGpu(b)) chain_.push_back(b.index);
    if (chain_.empty()) return true;

    // Blocks that the CPU also mines (verushash via --algorithm) can go without a GPU.
    bool required = false;
    for (int bi : chain_)
        required = required || cfg_.blocks[bi].device == brs::Device::Gpu || !cfg_.blocks[bi].algo->cpuMineable();
    auto noGpu = [&](const std::string& why) {
        if (required) {
            err = why;
            return false;
        }
        log::info("gpu", why + "; mining on the CPU only");
        chain_.clear();
        return true;
    };
    if (!cuda::compiledIn()) return noGpu("this BRSMiner build has no CUDA support");
    if (cfg_.disableGpu || std::count(cfg_.disabledGpuVendors.begin(), cfg_.disabledGpuVendors.end(), "nvidia"))
        return noGpu(required ? "GPU mining is disabled (--disable-gpu / --disable-gpu-nvidia) but a GPU-only "
                                "algorithm was selected"
                              : "GPU mining is disabled (--disable-gpu / --disable-gpu-nvidia)");
    std::string cerr;
    auto all = cuda::devices(cerr);
    if (all.empty()) return noGpu("no CUDA device found" + (cerr.empty() ? std::string() : ": " + cerr));

    // --gpu-id selects devices by CUDA ordinal; per-GPU lists follow its order.
    std::vector<cuda::DeviceInfo> chosen;
    auto ids = gpuList(cfg_, "--gpu-id");
    if (ids.empty()) {
        chosen = all;
    } else {
        for (const auto& s : ids) {
            int id = std::atoi(s.c_str());
            auto it = std::find_if(all.begin(), all.end(), [&](const cuda::DeviceInfo& d) { return d.ordinal == id; });
            if (it == all.end()) {
                err = "--gpu-id " + s + " does not exist (see --list-devices)";
                return false;
            }
            chosen.push_back(*it);
        }
    }

    auto intensity = gpuList(cfg_, "--gpu-intensity");
    auto offTemp = gpuList(cfg_, "--gpu-off-temperature");
    for (size_t i = 0; i < chosen.size(); ++i) {
        auto d = std::make_unique<Device>();
        d->ordinal = chosen[i].ordinal;
        d->name = chosen[i].name;
        d->pciBusId = chosen[i].pciBusId;
        d->intensity = perGpu(intensity, i, 0);
        d->offTemperature = perGpu(offTemp, i, 0);
        applyOverclock(*d, i);
        devices_.push_back(std::move(d));
    }

    std::string names;
    for (int bi : chain_) names += (names.empty() ? "" : " -> ") + cfg_.blocks[bi].algo->name;
    for (const auto& d : devices_)
        log::info("gpu", "GPU" + std::to_string(d->ordinal) + " " + d->name + " [" + d->pciBusId + "] mining " + names);

    if (auto it = cfg_.gpuOptions.find("--a0-oc-script"); it != cfg_.gpuOptions.end()) {
        log::info("gpu", "Running OC script " + it->second);
        platform::runScript(it->second);
    }

    running_ = true;
    for (auto& d : devices_) {
        Device* dp = d.get();
        dp->heartbeat = nowMs();
        dp->thread = std::thread([this, dp] { work(*dp); });
    }
    return true;
}

void GpuMiner::applyOverclock(const Device& d, size_t index) {
    if (cfg_.gpuOptions.count("--gpu-disable-oc")) return;
    if (cfg_.gpuOptions.count("--gpu-reset-oc")) nvml::resetDevice(d.pciBusId);
    struct Knob {
        const char* option;
        bool (*apply)(const std::string&, int, std::string&);
        const char* label;
    };
    static const Knob knobs[] = {
        {"--gpu-plimit0", nvml::setPowerLimit, "power limit W"},
        {"--gpu-cclock0", nvml::setLockedCoreClock, "core clock MHz"},
        {"--gpu-mclock0", nvml::setLockedMemClock, "memory clock MHz"},
        {"--gpu-coffset0", nvml::setCoreOffset, "core offset MHz"},
        {"--gpu-moffset0", nvml::setMemOffset, "memory offset MHz"},
        {"--gpu-fan0", nvml::setFanSpeed, "fan %"},
    };
    bool any = false;
    for (const auto& k : knobs) {
        auto list = gpuList(cfg_, k.option);
        if (list.empty()) continue;
        const std::string& raw = list.size() == 1 ? list[0] : (index < list.size() ? list[index] : std::string());
        if (raw.empty()) continue;
        int value = std::atoi(raw.c_str());
        std::string err;
        if (k.apply(d.pciBusId, value, err)) {
            any = true;
            log::info("gpu", "GPU" + std::to_string(d.ordinal) + ": " + k.label + " = " + std::to_string(value));
        } else {
            log::warn("gpu", "GPU" + std::to_string(d.ordinal) + ": cannot set " + k.label + ": " + err);
        }
    }
    if (any) {
        auto delay = gpuList(cfg_, "--oc-delay");
        int sec = std::clamp(delay.empty() ? 3 : std::atoi(delay[0].c_str()), 0, 120);
        std::this_thread::sleep_for(std::chrono::seconds(sec));
    }
}

void GpuMiner::stop() {
    if (!running_.exchange(false)) return;
    for (auto& d : devices_)
        if (d->thread.joinable()) d->thread.join();
    nvml::resetAll();  // undoes only what applyOverclock changed
}

std::shared_ptr<Job> GpuMiner::pickJob() const {
    for (int bi : chain_)
        if (auto job = pools_[bi]->currentJob()) return job;
    return nullptr;
}

void GpuMiner::work(Device& d) {
    platform::setThreadName("brs-gpu" + std::to_string(d.ordinal));
    const std::string tag = "gpu" + std::to_string(d.ordinal);
    std::string err;
    std::unique_ptr<cuda::QuantusSearcher> quantus;
    std::unique_ptr<pearl::Engine> pearlEngine;
    bool pearlFailed = false;
    // Verus: the CPU hasher prepares each round and re-checks every GPU candidate.
    std::unique_ptr<cuda::VerusSearcher> verusGpu;
    std::unique_ptr<verus::Hasher> verusCpu;
    verus::Work verusWork;
    uint64_t verusSeq = 0, verusCounter = 0, verusBatch = 0, verusBad = 0;
    uint32_t verusRound = 0;
    std::vector<uint32_t> verusFound;

    std::random_device rd;
    std::mt19937_64 rng((uint64_t(rd()) << 32) ^ rd() ^ uint64_t(d.ordinal) << 56);
    uint64_t batch = 0, lastSeq = 0, counter = 0;
    uint8_t nonce[64];
    std::vector<uint64_t> candidates;
    const bool rawBatch = d.intensity > 31;
    const int targetMs = d.intensity > 0 && d.intensity <= 31 ? d.intensity * 10 : kDefaultBatchMs;

    while (running_) {
        d.heartbeat = nowMs();
        if (d.paused) {
            d.block = -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        auto job = pickJob();
        if (!job || (job->algo->impl == Impl::Pearl && pearlFailed)) {
            d.block = -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        d.block = job->block;

        if (job->algo->impl == Impl::Pearl) {
            if (!pearlEngine) {
                pearl::EngineOptions opts;
                opts.cpuThreads = std::max(2, std::min(16, platform::cpu().logical / 2));
                for (const auto& spec : gpuList(cfg_, "--gpu-extra-config")) pearl::applyExtraConfig(spec, opts);
                log::info(tag, "Pearl: preparing " + std::to_string(opts.m) + "x" + std::to_string(opts.cfg.k) +
                                   " A matrix, rounds of " + std::to_string(opts.n) + " columns, rank " +
                                   std::to_string(opts.cfg.rank) + ", 16x16 tiles");
                pearlEngine = std::make_unique<pearl::Engine>(d.ordinal, opts);
                if (!pearlEngine->init(err)) {
                    log::error(tag, "Pearl engine failed to start: " + err);
                    pearlEngine.reset();
                    pearlFailed = true;
                    continue;
                }
            }
            const uint64_t seq = job->seq;
            auto current = [&] {
                d.heartbeat = nowMs();
                auto now = pickJob();
                return running_ && !d.paused && now && now->seq == seq;
            };
            auto submit = [&](Share&& s) { pools_[s.block]->submit(s); };
            uint64_t macs = pearlEngine->mineRound(*job, current, submit, err);
            if (!err.empty()) {
                log::error(tag, "Pearl round failed: " + err);
                err.clear();
                std::this_thread::sleep_for(std::chrono::seconds(2));
            }
            d.hashes.fetch_add(macs, std::memory_order_relaxed);
            continue;
        }

        if (job->algo->impl == Impl::Verus) {
            if (!verusGpu) {
                verusGpu = cuda::VerusSearcher::create(d.ordinal, err);
                if (!verusGpu) {
                    log::error(tag, "Cannot initialise CUDA device for verushash: " + err);
                    err.clear();
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    continue;
                }
                if (!verusCpu) verusCpu = std::make_unique<verus::Hasher>();
                verusBatch = rawBatch ? uint64_t(d.intensity) : verusGpu->launchSize() * 16;
                verusSeq = 0;
            }
            const uint64_t launch = verusGpu->launchSize();
            if (job->seq != verusSeq || verusCounter >= 0x100000000ULL) {
                // A new nNonce round: GPUs use worker ids 0xF00 + ordinal, above the CPU threads'.
                verus::buildWork(*job, (uint32_t(0xF00 + d.ordinal) << 20) | (verusRound++ & 0xFFFFF), verusWork);
                verusCpu->setVersion23(verusWork.v23);
                if (!verusCpu->prepare(verusWork.data.data(), verusWork.data.size()) || verusCpu->tailLength() != 15) {
                    log::error(tag, "Unexpected Verus solution layout (" + std::to_string(job->solution.size()) +
                                        " bytes)");
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    continue;
                }
                uint8_t state[64];
                verusCpu->exportState(state);
                if (!verusGpu->setWork(state, verusCpu->key(), verusWork.v23, job->target.w[3], err)) {
                    log::error(tag, "CUDA error: " + err + "; restarting the device worker in 5 s");
                    err.clear();
                    verusGpu.reset();
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    continue;
                }
                verusSeq = job->seq;
                verusCounter = 0;
            }
            const uint64_t remaining = 0x100000000ULL - verusCounter;
            uint64_t searched = 0, t0 = nowMs();
            if (!verusGpu->search(uint32_t(verusCounter), std::min(verusBatch, remaining), verusFound, searched,
                                  err)) {
                log::error(tag, "CUDA error: " + err + "; restarting the device worker in 5 s");
                err.clear();
                verusGpu.reset();
                std::this_thread::sleep_for(std::chrono::seconds(5));
                continue;
            }
            const uint64_t elapsed = std::max<uint64_t>(1, nowMs() - t0);
            uint8_t full[32];
            for (uint32_t c : verusFound) {
                if (c < verusCounter) continue;  // the launch ran past 2^32 and wrapped to counters already searched
                verusCpu->mineTop(verus::kCounterOffset, c, full);
                uint64_t top;
                std::memcpy(&top, full + 24, 8);
                if (top > job->target.w[3]) {  // the GPU's result does not match the CPU's
                    if (verusBad++ < 5) log::warn(tag, "verushash: a GPU result failed the CPU check; discarded");
                    continue;
                }
                if (U256::fromLE(full) <= job->target)
                    pools_[job->block]->submit(verus::makeShare(*job, verusWork, c, full));
            }
            const uint64_t valid = std::min(searched, remaining);
            verusCounter += valid;
            d.hashes.fetch_add(valid, std::memory_order_relaxed);
            if (!rawBatch) {  // keep each batch near targetMs so job switches stay prompt
                double scale = std::clamp(double(targetMs) / double(elapsed), 0.5, 2.0);
                verusBatch = std::max<uint64_t>(launch, uint64_t(double(verusBatch) * scale) / launch * launch);
            }
            continue;
        }

        if (job->algo->impl != Impl::Quantus) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        if (!quantus) {
            quantus = cuda::QuantusSearcher::create(d.ordinal, err);
            if (!quantus) {
                log::error(tag, "Cannot initialise CUDA device: " + err);
                std::this_thread::sleep_for(std::chrono::seconds(5));
                continue;
            }
            batch = rawBatch ? uint64_t(d.intensity) : quantus->launchSize() * 64;
            lastSeq = 0;
        }
        const uint64_t launch = quantus->launchSize();
        if (job->seq != lastSeq) {
            // nonce[0..31] = pool extranonce || 8 random bytes (unique per device) || zeros
            std::memset(nonce, 0, sizeof(nonce));
            std::memcpy(nonce, job->extranonce.data(), job->extranonce.size());
            uint64_t salt = rng();
            std::memcpy(nonce + job->extranonce.size(), &salt, 8);
            uint64_t mid[12];
            qpow::midstate(job->header.data(), nonce, mid);
            uint64_t target0 = 0;
            for (int i = 0; i < 8; ++i) target0 = (target0 << 8) | job->target512[i];
            quantus->setWork(mid, target0);
            lastSeq = job->seq;
            counter = 0;
        }

        uint64_t searched = 0, t0 = nowMs();
        if (!quantus->search(counter, batch, candidates, searched, err)) {
            log::error(tag, "CUDA error: " + err + "; restarting the device worker in 5 s");
            std::this_thread::sleep_for(std::chrono::seconds(5));
            quantus.reset();
            continue;
        }
        uint64_t elapsed = std::max<uint64_t>(1, nowMs() - t0);

        for (uint64_t c : candidates) {
            uint8_t n[64], h[64];
            std::memcpy(n, nonce, 64);
            for (int b = 0; b < 8; ++b) n[56 + b] = uint8_t(c >> (56 - 8 * b));
            qpow::hash(job->header.data(), n, h);
            if (std::memcmp(h, job->target512, 64) >= 0) continue;  // word 0 tied, full value not below target
            Share s;
            s.block = job->block;
            s.jobSeq = job->seq;
            s.jobId = job->jobId;
            s.nonceBytes.assign(n, n + 64);
            s.result.assign(h, h + 64);
            s.difficulty = difficulty512(h);
            pools_[job->block]->submit(s);
        }
        counter += searched;
        d.hashes.fetch_add(searched, std::memory_order_relaxed);

        if (!rawBatch) {  // keep each batch near targetMs so job switches stay prompt
            double scale = std::clamp(double(targetMs) / double(elapsed), 0.5, 2.0);
            batch = std::max<uint64_t>(launch, uint64_t(double(batch) * scale) / launch * launch);
        }
    }
}

void GpuMiner::sample() {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    uint64_t now = nowMs();
    for (auto& d : devices_) {
        d->samples.emplace_back(now, d->hashes.load());
        while (!d->samples.empty() && now - d->samples.front().first > 15 * 60 * 1000 + 2000) d->samples.pop_front();
        if (cfg_.gpuSensorsDisable) continue;
        nvml::Sensors s;
        if (nvml::readSensors(d->pciBusId, s)) d->sensors = s;
        if (d->offTemperature > 0 && d->sensors.temperature >= 0) {
            if (!d->paused && d->sensors.temperature >= d->offTemperature) {
                d->paused = true;
                log::warn("gpu", "GPU" + std::to_string(d->ordinal) + " reached " +
                                     std::to_string(d->sensors.temperature) + "C, pausing until it cools down");
            } else if (d->paused && d->sensors.temperature <= d->offTemperature - 5) {
                d->paused = false;
                log::info("gpu", "GPU" + std::to_string(d->ordinal) + " cooled to " +
                                     std::to_string(d->sensors.temperature) + "C, resuming");
            }
        }
    }
}

std::vector<GpuInfo> GpuMiner::devices() const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    std::vector<GpuInfo> out;
    for (const auto& d : devices_) {
        GpuInfo g;
        g.id = d->ordinal;
        g.name = d->name;
        g.pciBusId = d->pciBusId;
        g.block = d->block.load();
        g.paused = d->paused.load();
        g.hashes = d->hashes.load();
        g.hashrate10s = windowRate(d->samples, 10);
        g.hashrate60s = windowRate(d->samples, 60);
        g.sensors = d->sensors;
        out.push_back(g);
    }
    return out;
}

double GpuMiner::blockHashrate(int block, int windowSec) const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    double sum = 0;
    for (const auto& d : devices_)
        if (d->block.load() == block) sum += windowRate(d->samples, windowSec);
    return sum;
}

double GpuMiner::totalHashrate(int windowSec) const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    double sum = 0;
    for (const auto& d : devices_) sum += windowRate(d->samples, windowSec);
    return sum;
}

uint64_t GpuMiner::maxStallMs() const {
    uint64_t now = nowMs(), worst = 0;
    for (const auto& d : devices_) {
        uint64_t hb = d->heartbeat.load();
        if (now > hb) worst = std::max(worst, now - hb);
    }
    return worst;
}

}  // namespace brs
