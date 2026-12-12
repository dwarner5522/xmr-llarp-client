#include "PoolManager.h"

#include <cmath>
#include <cstdio>

#include "Log.h"
#include "net/Stratum.h"

namespace brs {

namespace {

std::string fmtDiff(double d) {
    char buf[32];
    if (d >= 1e9) std::snprintf(buf, sizeof(buf), "%.2fG", d / 1e9);
    else if (d >= 1e6) std::snprintf(buf, sizeof(buf), "%.2fM", d / 1e6);
    else if (d >= 1e3) std::snprintf(buf, sizeof(buf), "%.2fK", d / 1e3);
    else std::snprintf(buf, sizeof(buf), "%.4g", d);
    return buf;
}

}  // namespace

PoolManager::PoolManager(const AlgoBlock& block, const Config& cfg, std::atomic<uint64_t>& jobVersion)
    : block_(block), cfg_(cfg), jobVersion_(jobVersion) {
    net_.proxy = cfg.proxy;
    net_.dohProvider = cfg.dnsOverHttps;
}

PoolManager::~PoolManager() { stop(); }

void PoolManager::start() {
    running_ = true;
    thread_ = std::thread([this] { run(); });
}

void PoolManager::stop() {
    if (!running_.exchange(false)) return;
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::shared_ptr<Job> PoolManager::currentJob() const {
    std::lock_guard<std::mutex> lock(jobMutex_);
    return job_;
}

void PoolManager::setJob(std::shared_ptr<Job> job) {
    {
        std::lock_guard<std::mutex> lock(jobMutex_);
        job_ = std::move(job);
    }
    jobVersion_.fetch_add(1);
}

void PoolManager::submit(const Share& share) {
    std::lock_guard<std::mutex> lock(shareMutex_);
    shares_.push_back(share);
}

PoolStats PoolManager::stats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return stats_;
}

void PoolManager::sleepFor(int seconds) {
    std::unique_lock<std::mutex> lock(wakeMutex_);
    wake_.wait_for(lock, std::chrono::seconds(seconds), [this] { return !running_; });
}

void PoolManager::run() {
    setAbortFlag(&running_);
    const size_t n = block_.pools.size();
    size_t index = 0;
    int failures = 0;
    while (running_) {
        bool switchToMain = false;
        bool healthy = session(index, switchToMain);
        setJob(nullptr);  // lets fallback algorithms take over while we reconnect
        if (!running_) break;

        if (switchToMain) {
            index = 0;
            failures = 0;
            continue;
        }
        failures = healthy ? 0 : failures + 1;
        if (failures >= cfg_.giveUpLimit && n > 1) {
            size_t next = (index + 1) % n;
            log::warn(tag(), "Giving up on " + block_.pools[index].url() + " after " + std::to_string(failures) +
                                 " attempts, switching to " + block_.pools[next].url());
            index = next;
            failures = 0;
            continue;
        }
        log::info(tag(), "Reconnecting in " + std::to_string(cfg_.retryTime) + " s");
        sleepFor(cfg_.retryTime);
    }
}

bool PoolManager::session(size_t poolIndex, bool& switchToMain) {
    const PoolConfig& pool = block_.pools[poolIndex];
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.poolUrl = pool.url();
        stats_.connected = false;
    }
    log::info(tag(), "Connecting to " + pool.url() + (pool.tls ? " (TLS)" : "") +
                         (cfg_.proxy.empty() ? "" : " via SOCKS5 proxy") + " [" + block_.algo->name + "]");

    Connection conn;
    std::string err;
    if (!conn.open(pool.host, pool.port, pool.tls, pool.keepalive, net_, err)) {
        log::error(tag(), "Connection to " + pool.url() + " failed: " + err);
        return false;
    }
    if (pool.tls) log::info(tag(), "TLS certificate fingerprint (SHA-256): " + conn.tlsFingerprint());

    std::string fatal;
    bool reconnectRequested = false;
    bool gotJob = false;
    uint64_t lastJobMs = nowMs();
    uint64_t connectedAt = nowMs();
    uint64_t lastKeepalive = nowMs();
    uint64_t rejectedThisConnection = 0;

    StratumEvents ev;
    ev.onJob = [&](std::shared_ptr<Job> job) {
        lastJobMs = nowMs();
        gotJob = true;
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            stats_.difficulty = job->difficulty;
            stats_.height = job->height;
        }
        log::info(tag(), "New job " + job->jobId + " diff " + fmtDiff(job->difficulty) +
                             (job->height ? " height " + std::to_string(job->height) : ""));
        setJob(std::move(job));
    };
    ev.onResult = [&](bool ok, const std::string& reason, double diff, uint64_t latency) {
        std::lock_guard<std::mutex> lock(statsMutex_);
        latencySum_ += latency;
        ++latencyCount_;
        stats_.avgLatencyMs = latencySum_ / latencyCount_;
        if (ok) {
            ++stats_.accepted;
            stats_.lastAcceptedMs = nowMs();
            log::notice(tag(), "Share accepted (" + std::to_string(stats_.accepted) + "/" +
                                   std::to_string(stats_.rejected) + ") diff " + fmtDiff(diff) + " " +
                                   std::to_string(latency) + " ms");
        } else {
            ++stats_.rejected;
            ++rejectedThisConnection;
            log::warn(tag(), "Share rejected (" + std::to_string(stats_.accepted) + "/" +
                                 std::to_string(stats_.rejected) + "): " + reason);
        }
    };
    ev.onFatal = [&](const std::string& msg) { fatal = msg; };
    ev.onReconnectRequest = [&] { reconnectRequested = true; };

    auto client = createStratumClient(conn, pool, block_, cfg_, ev);
    if (!client->start()) {
        log::error(tag(), "Failed to send login to " + pool.url());
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.connected = true;
        stats_.connectedSinceMs = connectedAt;
        stats_.tlsFingerprint = conn.tlsFingerprint();
    }
    {
        // Shares found for a previous connection can't be submitted here.
        std::lock_guard<std::mutex> lock(shareMutex_);
        shares_.clear();
    }

    bool healthy = false;
    while (running_) {
        std::string line;
        int r = conn.readLine(line, 200);
        if (r < 0) {
            log::warn(tag(), "Connection to " + pool.url() + " closed");
            break;
        }
        if (r == 1 && !line.empty()) {
            try {
                client->handle(nlohmann::json::parse(line));
            } catch (const std::exception& e) {
                log::warn(tag(), std::string("Bad message from pool: ") + e.what());
            }
        }
        if (!fatal.empty()) {
            log::error(tag(), "Pool error: " + fatal);
            break;
        }
        if (gotJob) healthy = true;
        if (reconnectRequested) {
            log::info(tag(), "Pool requested reconnect");
            break;
        }

        // Submit queued shares.
        std::deque<Share> batch;
        {
            std::lock_guard<std::mutex> lock(shareMutex_);
            batch.swap(shares_);
        }
        auto current = currentJob();
        for (const auto& s : batch) {
            bool stale = !current || (s.jobSeq != current->seq && s.jobId != current->jobId);
            if (stale) {
                {
                    std::lock_guard<std::mutex> lock(statsMutex_);
                    ++stats_.stale;
                }
                if (!pool.sendStales) {
                    log::info(tag(), "Stale share discarded (job " + s.jobId + ")");
                    continue;
                }
            }
            log::debug(tag(), "Submitting nonce " + std::to_string(s.nonce) + " for job " + s.jobId);
            client->submit(s);
        }

        // Nonce space ran out: build a fresh job (new extranonce2) if the protocol allows.
        if (current && current->exhausted.load()) {
            if (auto fresh = client->regenerate()) setJob(fresh);
        }

        uint64_t now = nowMs();
        if (client->pendingSubmits() >= size_t(cfg_.maxNoSubmitResponses)) {
            log::warn(tag(), "Pool did not answer " + std::to_string(client->pendingSubmits()) +
                                 " submits, reconnecting");
            break;
        }
        if (pool.jobTimeout > 0 && now - lastJobMs > uint64_t(pool.jobTimeout) * 1000) {
            log::warn(tag(), "No new job for " + std::to_string(pool.jobTimeout) + " s, reconnecting");
            break;
        }
        if (rejectedThisConnection >= uint64_t(cfg_.maxRejectedShares)) {
            if (cfg_.enableRestartOnRejected && onRestartRequest) {
                onRestartRequest("too many rejected shares on " + pool.url());
                break;
            }
            log::warn(tag(), "Too many rejected shares on this connection, reconnecting");
            break;
        }
        if (now - lastKeepalive > 60000) {
            lastKeepalive = now;
            if (pool.keepalive) client->keepalive();
        }
        if (poolIndex != 0 && now - connectedAt > uint64_t(cfg_.mainPoolReconnect) * 1000) {
            log::info(tag(), "Trying to return to main pool " + block_.pools[0].url());
            switchToMain = true;
            break;
        }
    }
    conn.close();
    std::lock_guard<std::mutex> lock(statsMutex_);
    stats_.connected = false;
    return healthy;
}

}  // namespace brs
