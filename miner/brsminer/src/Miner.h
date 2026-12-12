#pragma once

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Config.h"
#include "PoolManager.h"

namespace brs {

struct ThreadInfo {
    int id = 0;
    int group = 0;
    int cpu = -1;
    int block = -1;          // algorithm block currently mined, -1 = idle
    double hashrate10s = 0;
    double hashrate60s = 0;
    uint64_t hashes = 0;
};

// CPU worker threads. Blocks with an explicit --cpu-threads value get their own
// thread group and run simultaneously; the remaining CPU blocks share one group
// that mines the first block with an active job (periodic / fallback mining).
class Miner {
public:
    Miner(const Config& cfg, std::vector<PoolManager*> pools, std::atomic<uint64_t>& jobVersion);
    ~Miner();

    bool start(std::string& err);
    void stop();

    // Rolls hashrate windows; call about once per second.
    void sample();
    std::vector<ThreadInfo> threads() const;
    double blockHashrate(int block, int windowSec) const;
    double totalHashrate(int windowSec) const;
    // Milliseconds since the most stalled busy worker last reported progress.
    uint64_t maxStallMs() const;
    size_t threadCount() const { return workers_.size(); }

private:
    struct Group {
        std::vector<int> chain;  // block indices in priority order
        int threads = 0;
    };
    struct Worker {
        int id = 0, group = 0, cpu = -1, priority = 2, intensity = 1;
        std::thread thread;
        std::atomic<uint64_t> hashes{0};
        std::atomic<int> block{-1};
        std::atomic<uint64_t> heartbeat{0};
        std::atomic<bool> initializing{false};
        std::deque<std::pair<uint64_t, uint64_t>> samples;  // (ms, hashes)
        uint32_t verusRound = 0;
    };

    const Config& cfg_;
    std::vector<PoolManager*> pools_;
    std::atomic<uint64_t>& jobVersion_;
    std::vector<Group> groups_;
    std::vector<std::unique_ptr<Worker>> workers_;
    std::atomic<bool> running_{false};
    mutable std::mutex sampleMutex_;

    void work(Worker& w);
    void verusWork(Worker& w, const std::shared_ptr<Job>& job, uint64_t version);
    std::shared_ptr<Job> pickJob(const Group& g) const;
    static double rate(const std::deque<std::pair<uint64_t, uint64_t>>& s, int windowSec);
};

}  // namespace brs
