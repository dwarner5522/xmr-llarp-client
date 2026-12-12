#pragma once

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Config.h"
#include "Job.h"

namespace axm {

struct ThreadInfo {
    int id = 0;
    int cpu = -1;
    std::string core;        // core type, e.g. "Cortex-A76"
    bool active = false;     // has a job and is hashing
    double hashrate10s = 0;
    double hashrate60s = 0;
    uint64_t hashes = 0;
};

// RandomX worker threads. On big.LITTLE CPUs threads are placed on the fast
// cores first (RK3588: Cortex-A76 cores 4-7, then Cortex-A55 cores 0-3).
class Miner {
public:
    Miner(const Config& cfg, JobSource& source, std::atomic<uint64_t>& jobVersion);
    ~Miner();

    bool start(std::string& err);
    void stop();

    // Thermal throttle: paused workers stop hashing until resumed.
    void setPaused(bool paused) { paused_ = paused; }
    bool paused() const { return paused_; }

    // Rolls hashrate windows; call about once per second.
    void sample();
    std::vector<ThreadInfo> threads() const;
    double totalHashrate(int windowSec) const;
    uint64_t totalHashes() const;
    // Milliseconds since the most stalled busy worker last reported progress.
    uint64_t maxStallMs() const;
    size_t threadCount() const { return workers_.size(); }

private:
    struct Worker {
        int id = 0, cpu = -1;
        std::thread thread;
        std::atomic<uint64_t> hashes{0};
        std::atomic<bool> active{false};
        std::atomic<uint64_t> heartbeat{0};
        std::atomic<bool> initializing{false};
        std::deque<std::pair<uint64_t, uint64_t>> samples;  // (ms, hashes)
    };

    const Config& cfg_;
    JobSource& source_;
    std::atomic<uint64_t>& jobVersion_;
    std::vector<std::unique_ptr<Worker>> workers_;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    mutable std::mutex sampleMutex_;

    void work(Worker& w);
    static double rate(const std::deque<std::pair<uint64_t, uint64_t>>& s, int windowSec);
};

}  // namespace axm
