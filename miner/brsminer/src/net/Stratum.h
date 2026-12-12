#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

#include "Config.h"
#include "Job.h"
#include "net/Socket.h"
#include "nlohmann/json.hpp"

namespace brs {

struct StratumEvents {
    std::function<void(std::shared_ptr<Job>)> onJob;
    // accepted, reason, share difficulty, response latency
    std::function<void(bool, const std::string&, double, uint64_t)> onResult;
    std::function<void(const std::string&)> onFatal;   // e.g. login rejected
    std::function<void()> onReconnectRequest;
};

// Base class for a protocol dialect speaking over a Connection.
class StratumClient {
public:
    StratumClient(Connection& conn, const PoolConfig& pool, const AlgoBlock& block, const Config& cfg,
                  StratumEvents events)
        : conn_(conn), pool_(pool), block_(block), cfg_(cfg), ev_(std::move(events)) {}
    virtual ~StratumClient() = default;

    virtual bool start() = 0;                         // subscribe / login
    virtual void handle(const nlohmann::json& msg) = 0;
    virtual bool submit(const Share& share) = 0;
    virtual void keepalive() {}
    // Builds a fresh job (e.g. new extranonce2) when the nonce space ran out.
    virtual std::shared_ptr<Job> regenerate() { return nullptr; }

    size_t pendingSubmits() const { return pending_.size(); }
    bool ready() const { return ready_; }

protected:
    Connection& conn_;
    PoolConfig pool_;
    const AlgoBlock& block_;
    const Config& cfg_;
    StratumEvents ev_;
    uint64_t nextId_ = 100;  // ids below 100 are reserved for subscribe/authorize/login
    bool ready_ = false;

    struct Pending { double difficulty; uint64_t sentMs; };
    std::map<uint64_t, Pending> pending_;

    double factor() const { return pool_.diffFactor > 0 ? pool_.diffFactor : block_.algo->diffFactor; }
    std::shared_ptr<Job> newJob() const;
    bool send(const nlohmann::json& j) { return conn_.sendLine(j.dump()); }
    void resolvePending(const nlohmann::json& msg);
};

std::unique_ptr<StratumClient> createStratumClient(Connection& conn, const PoolConfig& pool, const AlgoBlock& block,
                                                   const Config& cfg, StratumEvents events);

uint64_t nextJobSeq();

}  // namespace brs
