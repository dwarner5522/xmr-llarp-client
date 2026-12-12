#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

#include "Config.h"
#include "Job.h"
#include "net/Socket.h"
#include "nlohmann/json.hpp"

namespace axm {

struct StratumEvents {
    std::function<void(std::shared_ptr<Job>)> onJob;
    // accepted, reason, share difficulty, response latency
    std::function<void(bool, const std::string&, double, uint64_t)> onResult;
    std::function<void(const std::string&)> onFatal;   // e.g. login rejected
};

// Monero / CryptoNote JSON-RPC pool protocol: login / job / submit / keepalived.
class StratumClient {
public:
    StratumClient(Connection& conn, const PoolConfig& pool, StratumEvents events)
        : conn_(conn), pool_(pool), ev_(std::move(events)) {}

    bool start();  // sends login
    void handle(const nlohmann::json& msg);
    bool submit(const Share& share);
    void keepalive();

    size_t pendingSubmits() const { return pending_.size(); }
    bool ready() const { return ready_; }

private:
    static constexpr uint64_t kLoginId = 1;

    Connection& conn_;
    PoolConfig pool_;
    StratumEvents ev_;
    uint64_t nextId_ = 100;  // ids below 100 are reserved for login
    bool ready_ = false;
    std::string sessionId_;
    std::map<uint64_t, bool> keepaliveIds_;

    struct Pending { double difficulty; uint64_t sentMs; };
    std::map<uint64_t, Pending> pending_;

    bool send(const nlohmann::json& j) { return conn_.sendLine(j.dump()); }
    void resolvePending(const nlohmann::json& msg);
    void onJob(const nlohmann::json& j);
};

uint64_t nextJobSeq();

}  // namespace axm
