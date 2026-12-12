#include "pearl/PearlEngine.h"

#include <algorithm>
#include <cstring>
#include <random>
#include <thread>

#include "Log.h"
#include "Util.h"

namespace brs::pearl {

namespace {

// A and B are constant (every entry 64, the top of the verifier's [-64, 64]
// range); the only randomness the GPU multiplies is Pearl's own noise. Low-
// entropy operands toggle fewer tensor-core bits, so the GPU does about 7% more
// work per joule than with random matrices. Only A's round counter (8 bytes in
// [0, 63]) differs.
constexpr int8_t kMatrixValue = 64;

void uniformRowsParallel(bool isA, const Hash& key, uint32_t rank, size_t rows, int8_t* out, int threads) {
    std::vector<std::thread> pool;
    size_t per = (rows + threads - 1) / threads;
    for (int t = 0; t < threads; ++t) {
        size_t b = per * t, e = std::min(rows, b + per);
        if (b >= e) break;
        pool.emplace_back([=] { uniformRows(isA, key, rank, b, e, out + b * rank); });
    }
    for (auto& th : pool) th.join();
}

void toLE(const U256& v, uint8_t out[32]) {
    for (int i = 0; i < 4; ++i)
        for (int b = 0; b < 8; ++b) out[i * 8 + b] = uint8_t(v.w[i] >> (8 * b));
}

}  // namespace

Engine::Engine(int ordinal, EngineOptions opts) : ordinal_(ordinal), opts_(opts) {}

Engine::~Engine() {
    if (pending_.valid()) pending_.wait();
}

bool Engine::init(std::string& err) {
    const auto& c = opts_.cfg;
    opts_.queueDepth = std::clamp(opts_.queueDepth, 1, 16);
    // Two slots let the next round be prepared while one is searched. Deeper queues
    // can hold searches from earlier rounds too, and each of those rounds keeps its slot.
    const int slices = int((opts_.m + opts_.sliceRows - 1) / opts_.sliceRows);
    const int slots = 2 + (std::max(0, opts_.queueDepth - slices) + slices - 1) / slices;
    gpu_ = cuda::PearlSearcher::create(ordinal_, opts_.m, opts_.n, c.k, c.rank, slots, opts_.queueDepth, err);
    if (!gpu_) return false;
    rounds_.resize(size_t(slots));
    for (int slot = 0; slot < slots; ++slot) rounds_[size_t(slot)].host = gpu_->hostSlot(slot);
    // B is constant and stays fixed; only its commitment (keyed by the job) changes per job.
    b_.assign(paddedLen(size_t(opts_.n) * c.k), 0);
    std::memset(b_.data(), kMatrixValue, size_t(opts_.n) * c.k);
    std::random_device rd;
    roundCounter_ = (uint64_t(rd()) << 32 ^ rd()) & 0xFFFFFFFFFFFFULL;  // 48-bit A counter, random start
    bR_.resize(size_t(opts_.n) * c.rank);
    bPerm_.resize(size_t(c.k) * 2);
    return true;
}

// Per job: commit B, derive its noise (it depends only on the job key and B's
// root) and upload the noised B to the GPU.
bool Engine::setupJob(const Hash& jobKey, uint32_t certVersion, std::string& err) {
    const auto& c = opts_.cfg;
    treeB_ = std::make_unique<MerkleTree>(reinterpret_cast<const uint8_t*>(b_.data()), b_.size(), jobKey,
                                          opts_.cpuThreads);
    rootB_ = treeB_->root();
    const Hash bSeed = commitment(jobKey, Hash{}, rootB_, opts_.m, opts_.n, certVersion).bSeed;
    uniformRowsParallel(false, bSeed, c.rank, opts_.n, bR_.data(), opts_.cpuThreads);
    permutation(false, bSeed, c.k, c.rank, bPerm_.data());
    jobKeyB_ = jobKey;
    certB_ = certVersion;
    return gpu_->setB(b_.data(), bR_.data(), bPerm_.data(), err);
}

void Engine::prepare(Round& r, const Hash& jobKey, uint32_t certVersion, uint64_t seed) {
    const auto& c = opts_.cfg;
    const size_t aBytes = size_t(opts_.m) * c.k;  // a multiple of the 1 KB chunk size
    // The round counter lives in A's first bytes (each byte in [0, 63], inside
    // the verifier's [-64, 64] range); it makes every round's commitment unique.
    auto writeCounter = [&] {
        for (int i = 0; i < 8; ++i) r.host.a[i] = int8_t((seed >> (6 * i)) & 63);
    };
    if (!r.treeA) {
        // First use of this slot: the full constant A, uploaded completely.
        std::memset(r.host.a, kMatrixValue, aBytes);
        writeCounter();
        r.treeA = std::make_unique<MerkleTree>(reinterpret_cast<const uint8_t*>(r.host.a), aBytes, jobKey,
                                               opts_.cpuThreads);
        r.uploadBytes = aBytes;
    } else {
        writeCounter();
        if (r.jobKey != jobKey) {
            r.treeA = std::make_unique<MerkleTree>(reinterpret_cast<const uint8_t*>(r.host.a), aBytes, jobKey,
                                                   opts_.cpuThreads);
        } else {
            r.treeA->updateChunk(0);
        }
        r.uploadBytes = std::max(r.uploadBytes, kChunk);  // the GPU copy differs only in chunk 0
    }
    r.jobKey = jobKey;
    r.certVersion = certVersion;
    r.staged = false;
    r.seeds = commitment(jobKey, r.treeA->root(), rootB_, opts_.m, opts_.n, certVersion);
    uniformRowsParallel(true, r.seeds.aSeed, c.rank, opts_.m, r.host.aL, opts_.cpuThreads);
    permutation(true, r.seeds.aSeed, c.k, c.rank, r.host.aPerm);
}

int Engine::freeSlot(int except) const {
    for (int i = 0; i < int(rounds_.size()); ++i)
        if (i != except && i != pendingSlot_ && rounds_[size_t(i)].inflight == 0) return i;
    return -1;
}

uint64_t Engine::collectOne(const std::function<void(Share&&)>& submit, std::string& err) {
    const Ticket t = queue_.front();
    queue_.pop_front();
    Round& r = rounds_[size_t(t.slot)];
    --r.inflight;
    std::vector<std::pair<uint32_t, uint32_t>> hits;
    if (!gpu_->collect(hits, err)) return 0;
    for (const auto& [tr, tc] : hits) {
        Share s;
        if (buildShare(t.job, r, tr, tc, t.bound, s)) submit(std::move(s));
    }
    return uint64_t(t.rows) * opts_.n * opts_.cfg.dotLength();
}

uint64_t Engine::drain(const std::function<void(Share&&)>& submit, std::string& err) {
    uint64_t macs = 0;
    while (!queue_.empty() && err.empty()) macs += collectOne(submit, err);
    return macs;
}

uint64_t Engine::mineRound(const Job& job, const std::function<bool()>& current,
                           const std::function<void(Share&&)>& submit, std::string& err) {
    const auto& c = opts_.cfg;
    Header header;
    std::memcpy(header.bytes.data(), job.header.data(), 76);
    const Hash jk = jobKey(header, c);
    uint64_t macs = 0;

    const uint64_t tWait = nowMs();
    if (treeB_ == nullptr || jobKeyB_ != jk || certB_ != job.certVersion) {
        // Queued searches still read the old B.
        macs += drain(submit, err);
        if (!err.empty()) return macs;
        const uint64_t tSetup = nowMs();
        if (pending_.valid()) pending_.wait();
        if (!setupJob(jk, job.certVersion, err)) return macs;
        log::debug("pearl", "new job: B setup " + std::to_string(nowMs() - tSetup) + " ms");
    }

    // Use the round prepared (and usually already staged) in the background if it matches this job.
    if (pending_.valid()) pending_.wait();
    int slot = pendingSlot_;
    pendingSlot_ = -1;
    if (slot < 0 || rounds_[size_t(slot)].jobKey != jk || rounds_[size_t(slot)].certVersion != job.certVersion) {
        while (slot < 0 && (slot = freeSlot(-1)) < 0) {
            macs += collectOne(submit, err);
            if (!err.empty()) return macs;
        }
        prepare(rounds_[size_t(slot)], jk, job.certVersion, ++roundCounter_);
    }
    current_ = slot;
    Round& r = rounds_[size_t(current_)];
    if (!r.staged) {
        if (!gpu_->stage(current_, r.uploadBytes, err)) return macs;
        r.staged = true;
        r.uploadBytes = 0;
    }
    const uint64_t waited = nowMs() - tWait;

    // Share bound: the pool target, rounded down to compact form like the verifier's nbits.
    uint8_t le[32];
    for (int i = 0; i < 32; ++i) le[i] = job.target512[31 - i];
    const uint32_t shareNbits = targetToNbits(U256::fromLE(le));
    const U256 bound = jackpotBound(shareNbits, c);
    uint8_t boundLE[32];
    toLE(bound, boundLE);

    // Prepare the next round on the CPU while the GPU searches this one, in a slot
    // with no search queued; once it is ready, stage it on the copy stream so it
    // uploads during this round.
    const uint32_t cert = job.certVersion;
    auto startNext = [&] {
        if (pendingSlot_ >= 0) return;
        const int next = freeSlot(current_);
        if (next < 0) return;
        pendingSlot_ = next;
        rounds_[size_t(next)].staged = false;
        const uint64_t seed = ++roundCounter_;
        pending_ = std::async(std::launch::async, [this, next, jk, cert, seed] {
            const uint64_t t0 = nowMs();
            prepare(rounds_[size_t(next)], jk, cert, seed);
            prepareMs_ = nowMs() - t0;
        });
    };
    auto stageNext = [&] {
        if (pendingSlot_ < 0 || rounds_[size_t(pendingSlot_)].staged ||
            pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return true;
        Round& n = rounds_[size_t(pendingSlot_)];
        if (!gpu_->stage(pendingSlot_, n.uploadBytes, err)) return false;
        n.staged = true;
        n.uploadBytes = 0;
        return true;
    };
    startNext();

    const JobRef ref{job.block, job.seq, job.jobId, job.difficulty};
    const uint64_t tSearch = nowMs();
    for (uint32_t row = 0; row < opts_.m; row += opts_.sliceRows) {
        if (!current()) break;
        // At most queueDepth searches on the GPU; hits are checked as searches finish.
        while (queue_.size() >= size_t(opts_.queueDepth)) {
            macs += collectOne(submit, err);
            if (!err.empty()) return macs;
            startNext();
            if (!stageNext()) return macs;
        }
        const uint32_t rows = std::min(opts_.sliceRows, opts_.m - row);
        if (!gpu_->launch(current_, row, rows, r.seeds.aSeed.data(), boundLE, err)) return macs;
        queue_.push_back({current_, rows, ref, bound});
        ++r.inflight;
        startNext();
        if (!stageNext()) return macs;
    }
    // The job is changing: hand over the queued hits now rather than with the next job.
    if (!current()) macs += drain(submit, err);

    log::debug("pearl", "round: waited " + std::to_string(waited) + " ms before searching, search " +
                            std::to_string(nowMs() - tSearch) + " ms, previous round prepared in " +
                            std::to_string(prepareMs_.load()) + " ms, next round staged early: " +
                            (pendingSlot_ >= 0 && rounds_[size_t(pendingSlot_)].staged ? "yes" : "no") +
                            ", queued " + std::to_string(queue_.size()));
    return macs;
}

bool Engine::buildShare(const JobRef& job, const Round& r, uint32_t row, uint32_t col, const U256& bound, Share& out) {
    const auto& c = opts_.cfg;
    std::vector<uint64_t> rows, cols;
    for (uint32_t d : c.rowPattern) rows.push_back(row + d);
    for (uint32_t d : c.colPattern) cols.push_back(col + d);
    if (rows.back() >= opts_.m || cols.back() >= opts_.n) {
        log::error("pearl", "GPU" + std::to_string(ordinal_) + " reported an out-of-range tile; not submitted");
        ++verifyFailures_;
        return false;
    }
    // Recompute the tile on the CPU before submitting anything.
    std::vector<int8_t> an(rows.size() * c.k), bn(cols.size() * c.k);
    noiseRowsAt(r.host.aL, r.host.aPerm, c.k, c.rank, rows, an.data());
    noiseRowsAt(bR_.data(), bPerm_.data(), c.k, c.rank, cols, bn.data());
    uint32_t jackpot[kJackpotWords];
    tileJackpot(c, r.host.a, b_.data(), row, col, an.data(), bn.data(), jackpot);
    Hash h = jackpotHash(jackpot, r.seeds.aSeed);
    U256 hv = U256::fromLE(h.data());
    if (!(hv <= bound)) {
        log::error("pearl", "GPU" + std::to_string(ordinal_) + " reported tile (" + std::to_string(row) + "," +
                                std::to_string(col) + ") that fails CPU verification; not submitted");
        ++verifyFailures_;
        return false;
    }

    PlainProof p;
    p.m = opts_.m;
    p.n = opts_.n;
    p.k = c.k;
    p.rank = c.rank;
    p.a.rows = rows;
    p.bt.rows = cols;
    p.a.proof = r.treeA->proof(MerkleTree::leavesForRows(rows, c.k));
    p.bt.proof = treeB_->proof(MerkleTree::leavesForRows(cols, c.k));

    out.block = job.block;
    out.jobSeq = job.seq;
    out.jobId = job.jobId;
    out.payload = base64(serialize(p));
    double hd = hv.toDouble();
    out.difficulty = hd > 0 ? job.difficulty * bound.toDouble() / hd : job.difficulty;
    return true;
}

void applyExtraConfig(const std::string& spec, EngineOptions& opts) {
    auto parts = split(spec, ':');
    if (parts.empty() || toLower(parts[0]) != "pearl") return;
    for (size_t i = 1; i < parts.size(); ++i) {
        auto kv = split(parts[i], '=');
        if (kv.size() != 2) continue;
        uint32_t v = uint32_t(std::strtoul(kv[1].c_str(), nullptr, 10));
        if (kv[0] == "m") opts.m = v;
        else if (kv[0] == "n") opts.n = v;
        else if (kv[0] == "k") opts.cfg.k = v;
        else if (kv[0] == "slice") opts.sliceRows = v;
        else if (kv[0] == "threads") opts.cpuThreads = int(v);
        else if (kv[0] == "queue") opts.queueDepth = int(v);
    }
}

bool selfTest() {
    // Pinned in zk-pow/src/api/seed.rs: job_key = 0x11.., hash_a = 0xAA.., hash_b = 0xBB.., m = 192, n = 320.
    Hash jk, ra, rb;
    jk.fill(0x11);
    ra.fill(0xAA);
    rb.fill(0xBB);
    struct Vec {
        uint32_t cert;
        const char *b, *a;
    };
    static const Vec vecs[] = {
        {1, "add6f7ea5feebf89c8a77e2ebfa0d82442e7dbb0046dbd48971861d12fcb0177",
         "483b07b6f73105030b9482255f37723f3fed69ae916724ee8291848b8c28794b"},
        {3, "60ed9b73c5a9599b200b6cd563e7f0d5d9a67d2402d85fd4ef966c580080d0e5",
         "301784168005ec833ab0aa60006f7fe7faaa95307d8c1fc6819b2ffdd717eccf"},
    };
    bool ok = true;
    for (const auto& v : vecs) {
        Seeds s = commitment(jk, ra, rb, 192, 320, v.cert);
        bool pass = toHex(s.bSeed.data(), 32) == v.b && toHex(s.aSeed.data(), 32) == v.a;
        ok = ok && pass;
        log::write(pass ? log::Level::Info : log::Level::Error, "test",
                   "pearl commitment (cert v" + std::to_string(v.cert) + ") " + (pass ? "OK" : "MISMATCH"));
    }
    return ok;
}

}  // namespace brs::pearl
