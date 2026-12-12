#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "Config.h"
#include "Job.h"
#include "net/Socket.h"

namespace brs {

struct PoolStats {
    std::string poolUrl;
    bool connected = false;
    uint64_t accepted = 0, rejected = 0, stale = 0;
    double difficulty = 0;
    uint64_t lastAcceptedMs = 0;
    uint64_t avgLatencyMs = 0;
    uint64_t connectedSinceMs = 0;
    uint64_t height = 0;
    std::string tlsFingerprint;
};

// Keeps one algorithm block connected to its pool list and publishes jobs.
class PoolManager {
public:
    PoolManager(const AlgoBlock& block, const Config& cfg, std::atomic<uint64_t>& jobVersion);
    ~PoolManager();

    void start();
    void stop();

    std::shared_ptr<Job> currentJob() const;
    void submit(const Share& share);
    PoolStats stats() const;
    const AlgoBlock& block() const { return block_; }

    // Invoked when the miner should restart (e.g. too many rejected shares).
    std::function<void(const std::string&)> onRestartRequest;

private:
    const AlgoBlock& block_;
    const Config& cfg_;
    std::atomic<uint64_t>& jobVersion_;
    NetOptions net_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex wakeMutex_;
    std::condition_variable wake_;

    mutable std::mutex jobMutex_;
    std::shared_ptr<Job> job_;

    std::mutex shareMutex_;
    std::deque<Share> shares_;

    mutable std::mutex statsMutex_;
    PoolStats stats_;
    uint64_t latencySum_ = 0, latencyCount_ = 0;

    void run();
    // Runs one connected session; returns true if the session was healthy.
    bool session(size_t poolIndex, bool& switchToMain);
    void setJob(std::shared_ptr<Job> job);
    void sleepFor(int seconds);
    std::string tag() const { return "pool#" + std::to_string(block_.index); }
};

}  // namespace brs
