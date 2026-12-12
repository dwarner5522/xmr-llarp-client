#include "Miner.h"

#include <algorithm>
#include <cstring>
#include <map>

#include "Log.h"
#include "Platform.h"
#include "hash/VerusHash.h"
#include "hash/VerusWork.h"

namespace brs {

namespace {

int autoThreads(const std::vector<const AlgoInfo*>& algos) {
    const auto& c = platform::cpu();
    int n = c.logical;
    for (const AlgoInfo* a : algos) {
        if (a->impl == Impl::RandomX && c.l3Bytes > 0 && !c.hybrid) {
            // RandomX scratchpads are 2 MB; more threads than L3 can hold hurts.
            // Hybrid (P/E-core) CPUs are the exception: measured on an
            // i9-14900F, 18 -> 24 -> 32 threads keeps adding hashrate.
            n = std::min(n, std::max(1, int(c.l3Bytes / (2u << 20))));
        }
    }
    return std::max(1, n);
}

std::vector<int> maskToCpus(uint64_t mask) {
    std::vector<int> cpus;
    for (int i = 0; i < 64; ++i)
        if (mask & (1ULL << i)) cpus.push_back(i);
    return cpus;
}

double shareDifficulty(const Job& job, const uint8_t hash[32]) {
    U256 h = U256::fromLE(hash);
    if (job.protocol == Protocol::CryptoNote) {
        uint64_t top = h.w[3];
        return top ? double(0xFFFFFFFFFFFFFFFFULL) / double(top) : 0;
    }
    return difficultyFromHash(h, job.diffFactor);
}

}  // namespace

Miner::Miner(const Config& cfg, std::vector<PoolManager*> pools, std::atomic<uint64_t>& jobVersion)
    : cfg_(cfg), pools_(std::move(pools)), jobVersion_(jobVersion) {}

Miner::~Miner() { stop(); }

bool Miner::start(std::string& err) {
    // Build thread groups.
    Group shared;
    for (const auto& b : cfg_.blocks) {
        if (b.device == Device::Gpu || !b.algo->cpuMineable()) continue;
        if (b.cpuThreads > 0) {
            Group g;
            g.chain = {b.index};
            g.threads = b.cpuThreads;
            groups_.push_back(g);
        } else {
            shared.chain.push_back(b.index);
        }
    }
    if (!shared.chain.empty()) {
        std::vector<const AlgoInfo*> algos;
        for (int i : shared.chain) algos.push_back(cfg_.blocks[i].algo);
        const AlgoBlock& first = cfg_.blocks[shared.chain[0]];
        int n = autoThreads(algos);
        n = std::max(1, n * first.cpuThreadsPercent / 100);
        n = std::max(1, n - first.cpuThreadsReduce);
        shared.threads = n;
        groups_.push_back(shared);
    }
    if (groups_.empty()) return true;  // GPU-only configuration

    const auto& order = platform::cpu().preferredOrder;
    size_t nextAuto = 0;
    int id = 0;
    for (size_t gi = 0; gi < groups_.size(); ++gi) {
        const Group& g = groups_[gi];
        const AlgoBlock& lead = cfg_.blocks[g.chain[0]];
        std::vector<int> cpus;
        if (lead.cpuAffinity) cpus = maskToCpus(lead.cpuAffinity);
        else if (lead.cpuNumaNode >= 0) cpus = platform::numaNodeCpus(lead.cpuNumaNode);
        if (lead.cpuNumaNode >= 0 && cpus.empty())
            log::warn("cpu", "NUMA node " + std::to_string(lead.cpuNumaNode) + " not found; ignoring --cpu-numa-bind");

        std::string names;
        for (int bi : g.chain) names += (names.empty() ? "" : " -> ") + cfg_.blocks[bi].algo->name;
        log::info("cpu", "Group " + std::to_string(gi) + ": " + std::to_string(g.threads) + " thread(s) mining " +
                             names);

        for (int t = 0; t < g.threads; ++t) {
            auto w = std::make_unique<Worker>();
            w->id = id++;
            w->group = int(gi);
            w->priority = lead.cpuThreadPriority;
            w->intensity = lead.cpuIntensity;
            if (!cpus.empty()) w->cpu = cpus[size_t(t) % cpus.size()];
            else if (!cfg_.disableAutoAffinity && !order.empty()) w->cpu = order[nextAuto++ % order.size()];
            workers_.push_back(std::move(w));
        }
    }
    if (int(workers_.size()) > platform::cpu().logical)
        log::warn("cpu", "Using more threads (" + std::to_string(workers_.size()) + ") than logical CPUs (" +
                             std::to_string(platform::cpu().logical) + ")");

    running_ = true;
    for (auto& w : workers_) {
        Worker* wp = w.get();
        wp->heartbeat = nowMs();
        wp->thread = std::thread([this, wp] { work(*wp); });
    }
    return true;
}

void Miner::stop() {
    if (!running_.exchange(false)) return;
    for (auto& w : workers_)
        if (w->thread.joinable()) w->thread.join();
}

std::shared_ptr<Job> Miner::pickJob(const Group& g) const {
    for (int bi : g.chain) {
        if (auto job = pools_[bi]->currentJob()) return job;
    }
    return nullptr;
}

void Miner::work(Worker& w) {
    platform::setThreadName("brs-cpu" + std::to_string(w.id));
    if (w.cpu >= 0 && !platform::setThreadAffinity(w.cpu))
        log::warn("cpu", "Thread " + std::to_string(w.id) + ": could not bind to CPU " + std::to_string(w.cpu));
    platform::setThreadPriority(w.priority);

    const Group& g = groups_[w.group];
    HasherOptions hopts;
    hopts.hugePages = !cfg_.disableHugePages;
    hopts.use1GbPages = cfg_.randomx1GbPages;
    hopts.lightMode = cfg_.randomxLightMode;
    std::map<const AlgoInfo*, std::unique_ptr<Hasher>> hashers;
    uint64_t lastSeq = 0;

    const int batch = 8 * w.intensity;
    uint8_t out[32];

    while (running_) {
        w.heartbeat = nowMs();
        uint64_t version = jobVersion_.load();
        auto job = pickJob(g);
        if (!job) {
            w.block = -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        if (job->algo->impl == Impl::Verus) {
            w.block = job->block;
            verusWork(w, job, version);
            continue;
        }

        auto& hasher = hashers[job->algo];
        if (!hasher) hasher = createHasher(*job->algo, hopts);
        if (!hasher) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        if (!job->seed.empty() && job->seq != lastSeq) {
            w.initializing = true;
            bool ok = hasher->setSeed(job->seed);  // cheap unless the seed changed
            w.initializing = false;
            w.heartbeat = nowMs();
            if (!ok) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                continue;
            }
        }
        lastSeq = job->seq;
        w.block = job->block;

        Bytes blob = job->blob;
        uint8_t* noncePtr = blob.data() + job->nonceOffset;
        const uint64_t space = job->nonceSpace();
        PoolManager* pool = pools_[job->block];

        auto check = [&](uint32_t nonce, const uint8_t hash[32]) {
            if (!(U256::fromLE(hash) <= job->target)) return;
            Share s;
            s.block = job->block;
            s.jobSeq = job->seq;
            s.jobId = job->jobId;
            s.nonce = nonce;
            std::memcpy(s.hash, hash, 32);
            s.difficulty = shareDifficulty(*job, hash);
            s.extranonce2 = job->extranonce2;
            s.ntime = job->ntime;
            pool->submit(s);
        };
        std::vector<uint32_t> nonces(batch);

        while (running_ && jobVersion_.load() == version) {
            // Claim a batch of nonces from the job's shared counter.
            int count = 0;
            for (; count < batch; ++count) {
                uint64_t c = job->nonceCounter.fetch_add(1, std::memory_order_relaxed);
                if (c >= space) {
                    job->exhausted = true;
                    break;
                }
                nonces[count] = job->nonceAt(c);
            }
            hasher->beginBatch();
            if (count > 0 && hasher->pipelined()) {
                std::memcpy(noncePtr, &nonces[0], 4);  // little-endian on x86-64
                hasher->hashFirst(blob.data(), blob.size());
                for (int i = 1; i < count; ++i) {
                    std::memcpy(noncePtr, &nonces[i], 4);
                    hasher->hashNext(blob.data(), blob.size(), out);
                    check(nonces[i - 1], out);
                }
                hasher->hashLast(out);
                check(nonces[count - 1], out);
            } else {
                for (int i = 0; i < count; ++i) {
                    std::memcpy(noncePtr, &nonces[i], 4);
                    hasher->hash(blob.data(), blob.size(), out);
                    check(nonces[i], out);
                }
            }
            hasher->endBatch();
            w.hashes.fetch_add(uint64_t(count), std::memory_order_relaxed);
            w.heartbeat = nowMs();
            if (count < batch) {  // nonce space exhausted; wait for a fresh job
                while (running_ && jobVersion_.load() == version)
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
    }
    hashers.clear();
}

// VerusHash 2.2, or 2.3 for solution version >= 9 (mainnet since 2026-12-04).
// The job layout and nonce space are described in hash/VerusWork.h.
void Miner::verusWork(Worker& w, const std::shared_ptr<Job>& job, uint64_t version) {
    static const bool supported = verus::cpuSupported();
    if (!supported) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            log::error("cpu", "verushash needs a CPU with AES-NI, PCLMULQDQ and AVX");
        }
        std::this_thread::sleep_for(std::chrono::seconds(5));
        return;
    }
    thread_local std::unique_ptr<verus::Hasher> hasher;
    if (!hasher) hasher = std::make_unique<verus::Hasher>();

    // Our part of nNonce: worker id (12 bits) | round (20 bits).
    thread_local verus::Work work;
    verus::buildWork(*job, (uint32_t(w.id) << 20) | (w.verusRound++ & 0xFFFFF), work);
    hasher->setVersion23(work.v23);
    if (!hasher->prepare(work.data.data(), work.data.size()) || hasher->tailLength() != 15) {
        log::error("cpu", "Unexpected Verus solution layout (" + std::to_string(job->solution.size()) + " bytes)");
        std::this_thread::sleep_for(std::chrono::seconds(5));
        return;
    }

    const U256 target = job->target;
    const uint32_t targetTop = uint32_t(target.w[3] >> 32);
    PoolManager* pool = pools_[job->block];
    uint8_t full[32];
    uint64_t counter = 0;
    while (running_ && jobVersion_.load() == version && counter <= 0xFFFFFFFFULL) {
        const uint64_t begin = counter;
        const uint64_t end = std::min<uint64_t>(counter + 4096, 0x100000000ULL);
        for (; counter < end; ++counter) {
            if (hasher->mineTop(verus::kCounterOffset, uint32_t(counter), nullptr) > targetTop) continue;
            hasher->mineTop(verus::kCounterOffset, uint32_t(counter), full);
            if (!(U256::fromLE(full) <= target)) continue;
            pool->submit(verus::makeShare(*job, work, uint32_t(counter), full));
        }
        w.hashes.fetch_add(end - begin, std::memory_order_relaxed);
        w.heartbeat = nowMs();
    }
}

void Miner::sample() {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    uint64_t now = nowMs();
    for (auto& w : workers_) {
        w->samples.emplace_back(now, w->hashes.load());
        while (!w->samples.empty() && now - w->samples.front().first > 15 * 60 * 1000 + 2000)
            w->samples.pop_front();
    }
}

double Miner::rate(const std::deque<std::pair<uint64_t, uint64_t>>& s, int windowSec) {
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

std::vector<ThreadInfo> Miner::threads() const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    std::vector<ThreadInfo> out;
    for (const auto& w : workers_) {
        ThreadInfo t;
        t.id = w->id;
        t.group = w->group;
        t.cpu = w->cpu;
        t.block = w->block.load();
        t.hashes = w->hashes.load();
        t.hashrate10s = rate(w->samples, 10);
        t.hashrate60s = rate(w->samples, 60);
        out.push_back(t);
    }
    return out;
}

double Miner::blockHashrate(int block, int windowSec) const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    double sum = 0;
    for (const auto& w : workers_)
        if (w->block.load() == block) sum += rate(w->samples, windowSec);
    return sum;
}

double Miner::totalHashrate(int windowSec) const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    double sum = 0;
    for (const auto& w : workers_) sum += rate(w->samples, windowSec);
    return sum;
}

uint64_t Miner::maxStallMs() const {
    uint64_t now = nowMs(), worst = 0;
    for (const auto& w : workers_) {
        if (w->initializing.load()) continue;
        uint64_t hb = w->heartbeat.load();
        if (now > hb) worst = std::max(worst, now - hb);
    }
    return worst;
}

}  // namespace brs
