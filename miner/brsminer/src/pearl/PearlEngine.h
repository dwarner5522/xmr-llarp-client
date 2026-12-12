#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "Job.h"
#include "gpu/CudaBackend.h"
#include "pearl/PearlCore.h"

namespace brs::pearl {

struct EngineOptions {
    uint32_t m = 32768;          // rows of A (a fresh A every round)
    uint32_t n = 131072;         // rows of Bt (fixed; committed and noised once per job)
    Config cfg;                  // k = 4096, rank = 128, thread-owned 8 x 16 tiles
    uint32_t sliceRows = 8192;   // rows per kernel launch: job-change latency, and the A rows kept in L2
    int cpuThreads = 8;
    // Searches kept queued on the GPU. Measured with RandomX on all CPU threads,
    // deeper queues did not help (1: 127.2, 2: 126.6, 3: 125.2, 6: 125.0 TH/s).
    int queueDepth = 1;
};

// One GPU's Pearl miner. B is random and fixed; per job it is committed and
// noised once (B's noise seed depends only on the job and B). A round changes
// an 8-byte counter at the start of A: that is enough for a new commitment,
// hence new noise everywhere, while the Merkle tree is updated along a single
// path and only one 1 KB chunk is re-uploaded. The GPU searches every jackpot
// tile of A x Bt once per round.
class Engine {
public:
    Engine(int ordinal, EngineOptions opts);
    ~Engine();

    bool init(std::string& err);
    // Mines one round of `job` (stopping early when `current()` turns false) and
    // hands qualifying shares to `submit`. Up to queueDepth searches stay queued
    // on the GPU across calls; their hits are checked as they finish, and all of
    // them when the job changes. Returns the multiply-accumulates finished.
    uint64_t mineRound(const Job& job, const std::function<bool()>& current,
                       const std::function<void(Share&&)>& submit, std::string& err);

    const EngineOptions& options() const { return opts_; }
    // GPU-reported tiles that failed the CPU re-check (a sign of an unstable GPU).
    uint64_t verifyFailures() const { return verifyFailures_; }

private:
    // A round's CPU-side data lives in the searcher's pinned slot buffers.
    struct Round {
        Hash jobKey{};
        uint32_t certVersion = 0;
        cuda::PearlHostSlot host;
        std::unique_ptr<MerkleTree> treeA;  // kept across rounds, updated incrementally
        Seeds seeds;
        bool staged = false;     // uploaded to the GPU slot
        size_t uploadBytes = 0;  // prefix of A that changed since the last upload
        int inflight = 0;        // queued searches reading this slot; it is reused only at 0
    };
    // What a share needs from its job, kept while the search is queued.
    struct JobRef {
        int block = 0;
        uint64_t seq = 0;
        std::string jobId;
        double difficulty = 0;
    };
    struct Ticket {  // one queued search, in GPU order
        int slot;
        uint32_t rows;
        JobRef job;
        U256 bound;
    };

    int ordinal_;
    EngineOptions opts_;
    std::unique_ptr<cuda::PearlSearcher> gpu_;
    // Fixed B and its per-job commitment and noise.
    std::vector<int8_t> b_;
    std::unique_ptr<MerkleTree> treeB_;
    Hash jobKeyB_{};
    uint32_t certB_ = 0;
    Hash rootB_{};
    std::vector<int8_t> bR_;
    std::vector<uint32_t> bPerm_;
    std::vector<Round> rounds_;
    int current_ = -1;       // slot of the round being searched
    int pendingSlot_ = -1;   // slot of the next round, prepared in the background by pending_
    std::future<void> pending_;
    std::deque<Ticket> queue_;
    uint64_t roundCounter_ = 0;
    uint64_t verifyFailures_ = 0;
    std::atomic<uint64_t> prepareMs_{0};  // CPU time of the last background round preparation

    void prepare(Round& r, const Hash& jobKey, uint32_t certVersion, uint64_t seed);
    bool setupJob(const Hash& jobKey, uint32_t certVersion, std::string& err);
    bool buildShare(const JobRef& job, const Round& r, uint32_t row, uint32_t col, const U256& bound, Share& out);
    // A slot with no queued search, other than `except`; -1 if none.
    int freeSlot(int except) const;
    // Waits for the oldest queued search and submits its verified hits; returns its work.
    uint64_t collectOne(const std::function<void(Share&&)>& submit, std::string& err);
    uint64_t drain(const std::function<void(Share&&)>& submit, std::string& err);
};

// Parses "--gpu-extra-config" style overrides: "pearl:m=65536:n=32768:k=4096".
void applyExtraConfig(const std::string& spec, EngineOptions& opts);

// Known-answer tests for the Pearl CPU primitives (commitment vectors pinned by
// the reference implementation).
bool selfTest();

}  // namespace brs::pearl
