#include "Miner.h"

#include <algorithm>
#include <cstring>

#include "Log.h"
#include "Platform.h"
#include "hash/RandomXHasher.h"

namespace axm {

namespace {

std::vector<int> maskToCpus(uint64_t mask) {
    std::vector<int> cpus;
    for (int i = 0; i < 64; ++i)
        if (mask & (1ULL << i)) cpus.push_back(i);
    return cpus;
}

std::string coreName(int cpuId) {
    for (const auto& k : platform::cpu().cores)
        if (k.id == cpuId) return k.name;
    return "";
}

double shareDifficulty(const uint8_t hash[32]) {
    uint64_t top = U256::fromLE(hash).w[3];
    return top ? double(0xFFFFFFFFFFFFFFFFULL) / double(top) : 0;
}

}  // namespace

Miner::Miner(const Config& cfg, JobSource& source, std::atomic<uint64_t>& jobVersion)
    : cfg_(cfg), source_(source), jobVersion_(jobVersion) {}

Miner::~Miner() { stop(); }

bool Miner::start(std::string& err) {
    const auto& c = platform::cpu();

    // CPUs eligible for mining, in placement order.
    std::vector<int> cpus;
    if (cfg_.cpuAffinity) {
        cpus = maskToCpus(cfg_.cpuAffinity);
    } else if (cfg_.cores == CoreSet::Big) {
        cpus = platform::bigCores();
    } else if (cfg_.cores == CoreSet::Little) {
        cpus = platform::littleCores();
        if (cpus.empty()) {
            err = "--cpu-cores little: this CPU has no LITTLE cores";
            return false;
        }
    } else {
        cpus = c.preferredOrder;
    }
    if (cpus.empty()) cpus = c.preferredOrder;

    // RandomX needs a 2 MB scratchpad per thread. On these SoCs it does not fit
    // in L2/L3 anyway, and every core still adds hashrate, so default to one
    // thread per selected core.
    int n = cfg_.cpuThreads;
    if (n <= 0) {
        n = int(cpus.size());
        n = std::max(1, n * cfg_.cpuThreadsPercent / 100);
        n = std::max(1, n - cfg_.cpuThreadsReduce);
    }
    if (n > c.logical)
        log::warn("cpu", "Using more threads (" + std::to_string(n) + ") than logical CPUs (" +
                             std::to_string(c.logical) + ")");

    for (int t = 0; t < n; ++t) {
        auto w = std::make_unique<Worker>();
        w->id = t;
        if (!cfg_.disableAutoAffinity || cfg_.cpuAffinity) w->cpu = cpus[size_t(t) % cpus.size()];
        workers_.push_back(std::move(w));
    }

    std::string placement;
    for (const auto& w : workers_) placement += (placement.empty() ? "" : ",") + std::to_string(w->cpu);
    log::info("cpu", std::to_string(n) + " RandomX thread(s)" +
                         (cfg_.disableAutoAffinity && !cfg_.cpuAffinity ? " (no CPU binding)"
                                                                        : " on CPU " + placement));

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

void Miner::work(Worker& w) {
    platform::setThreadName("axm-cpu" + std::to_string(w.id));
    if (w.cpu >= 0 && !platform::setThreadAffinity(w.cpu))
        log::warn("cpu", "Thread " + std::to_string(w.id) + ": could not bind to CPU " + std::to_string(w.cpu));
    platform::setThreadPriority(cfg_.cpuThreadPriority);

    HasherOptions hopts;
    hopts.hugePages = !cfg_.disableHugePages;
    hopts.use1GbPages = cfg_.randomx1GbPages;
    hopts.initThreads = cfg_.randomxInitThreads;
    hopts.lightMode = cfg_.randomxLightMode;
    std::unique_ptr<RandomXHasher> hasher;
    uint64_t lastSeq = 0;

    const int batch = 8 * cfg_.cpuIntensity;
    uint8_t out[32];
    std::vector<uint32_t> nonces(static_cast<size_t>(batch));

    while (running_) {
        w.heartbeat = nowMs();
        uint64_t version = jobVersion_.load();
        auto job = paused_ ? nullptr : source_.currentJob();
        if (!job) {
            w.active = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        if (!hasher) hasher = std::make_unique<RandomXHasher>(hopts);
        if (job->seq != lastSeq) {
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
        w.active = true;

        Bytes blob = job->blob;
        uint8_t* noncePtr = blob.data() + job->nonceOffset;
        const uint64_t space = job->nonceSpace();

        auto check = [&](uint32_t nonce, const uint8_t hash[32]) {
            if (!(U256::fromLE(hash) <= job->target)) return;
            Share s;
            s.jobSeq = job->seq;
            s.jobId = job->jobId;
            s.nonce = nonce;
            std::memcpy(s.hash, hash, 32);
            s.difficulty = shareDifficulty(hash);
            source_.submit(s);
        };
        // The nonce is stored little-endian; write it byte by byte so this is endian-independent.
        auto putNonce = [&](uint32_t v) {
            noncePtr[0] = uint8_t(v);
            noncePtr[1] = uint8_t(v >> 8);
            noncePtr[2] = uint8_t(v >> 16);
            noncePtr[3] = uint8_t(v >> 24);
        };

        while (running_ && !paused_ && jobVersion_.load() == version) {
            // Claim a batch of nonces from the job's shared counter.
            int count = 0;
            for (; count < batch; ++count) {
                uint64_t c = job->nonceCounter.fetch_add(1, std::memory_order_relaxed);
                if (c >= space) {
                    job->exhausted = true;
                    break;
                }
                nonces[size_t(count)] = job->nonceAt(c);
            }
            hasher->beginBatch();
            if (count > 0) {
                putNonce(nonces[0]);
                hasher->hashFirst(blob.data(), blob.size());
                for (int i = 1; i < count; ++i) {
                    putNonce(nonces[size_t(i)]);
                    hasher->hashNext(blob.data(), blob.size(), out);
                    check(nonces[size_t(i) - 1], out);
                }
                hasher->hashLast(out);
                check(nonces[size_t(count) - 1], out);
            }
            hasher->endBatch();
            w.hashes.fetch_add(uint64_t(count), std::memory_order_relaxed);
            w.heartbeat = nowMs();
            if (count < batch) {  // nonce space exhausted; wait for a fresh job
                while (running_ && jobVersion_.load() == version) {
                    w.heartbeat = nowMs();
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }
        }
    }
    w.active = false;
    hasher.reset();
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
        t.cpu = w->cpu;
        t.core = w->cpu >= 0 ? coreName(w->cpu) : "";
        t.active = w->active.load();
        t.hashes = w->hashes.load();
        t.hashrate10s = rate(w->samples, 10);
        t.hashrate60s = rate(w->samples, 60);
        out.push_back(t);
    }
    return out;
}

double Miner::totalHashrate(int windowSec) const {
    std::lock_guard<std::mutex> lock(sampleMutex_);
    double sum = 0;
    for (const auto& w : workers_) sum += rate(w->samples, windowSec);
    return sum;
}

uint64_t Miner::totalHashes() const {
    uint64_t sum = 0;
    for (const auto& w : workers_) sum += w->hashes.load();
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

}  // namespace axm
