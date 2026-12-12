#include "net/Stratum.h"

#include <atomic>
#include <cstring>

#include "Log.h"

namespace axm {

using nlohmann::json;

namespace {

const std::string kAgent = std::string("ARM-xmr-miner/") + AXM_VERSION;
const std::string kTag = "pool";

std::string errorText(const json& msg) {
    if (!msg.contains("error") || msg["error"].is_null()) return "";
    const json& e = msg["error"];
    if (e.is_string()) return e.get<std::string>();
    if (e.is_object()) return e.value("message", e.dump());
    if (e.is_array() && e.size() >= 2 && e[1].is_string()) return e[1].get<std::string>();
    return e.dump();
}

void putLe32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

}  // namespace

uint64_t nextJobSeq() {
    static std::atomic<uint64_t> seq{0};
    return ++seq;
}

bool StratumClient::start() {
    json params = {{"login", pool_.wallet}, {"pass", pool_.password}, {"agent", kAgent}, {"algo", {"rx/0"}}};
    if (!pool_.worker.empty()) params["rigid"] = pool_.worker;
    return send({{"id", kLoginId}, {"jsonrpc", "2.0"}, {"method", "login"}, {"params", params}});
}

void StratumClient::handle(const json& msg) {
    if (msg.contains("method") && msg["method"].is_string()) {
        std::string m = msg["method"].get<std::string>();
        if (m == "job" && msg.contains("params")) onJob(msg["params"]);
        return;
    }
    uint64_t id = msg.contains("id") && msg["id"].is_number() ? msg["id"].get<uint64_t>() : 0;
    if (id == kLoginId) {
        std::string err = errorText(msg);
        const json& r = msg.value("result", json());
        if (!err.empty() || !r.is_object()) {
            if (ev_.onFatal) ev_.onFatal("login failed" + (err.empty() ? "" : ": " + err));
            return;
        }
        sessionId_ = r.value("id", "");
        ready_ = true;
        log::notice(kTag, "Logged in as " + pool_.wallet.substr(0, 12) + "...");
        if (r.contains("job")) onJob(r["job"]);
    } else if (keepaliveIds_.erase(id)) {
        // keepalived ack
    } else {
        resolvePending(msg);
    }
}

bool StratumClient::submit(const Share& s) {
    uint64_t id = nextId_++;
    pending_[id] = {s.difficulty, nowMs()};
    uint8_t n[4];
    putLe32(n, s.nonce);
    return send({{"id", id},
                 {"jsonrpc", "2.0"},
                 {"method", "submit"},
                 {"params", {{"id", sessionId_}, {"job_id", s.jobId}, {"nonce", toHex(n, 4)},
                             {"result", toHex(s.hash, 32)}}}});
}

void StratumClient::keepalive() {
    if (!ready_) return;
    uint64_t id = nextId_++;
    keepaliveIds_[id] = true;
    send({{"id", id}, {"jsonrpc", "2.0"}, {"method", "keepalived"}, {"params", {{"id", sessionId_}}}});
}

void StratumClient::onJob(const json& j) {
    if (!j.is_object()) return;
    auto job = std::make_shared<Job>();
    job->seq = nextJobSeq();
    job->jobId = j.value("job_id", "");
    Bytes target;
    if (!fromHex(j.value("blob", ""), job->blob) || job->blob.size() < 43 ||
        !fromHex(j.value("target", ""), target) || (target.size() != 4 && target.size() != 8)) {
        log::warn(kTag, "Malformed job from pool: " + j.dump());
        return;
    }
    if (j.contains("algo") && j["algo"].is_string()) {
        std::string algo = j["algo"].get<std::string>();
        if (algo != "rx/0" && algo != "randomx") {
            log::warn(kTag, "Pool sent a job for '" + algo + "'; only rx/0 is supported, ignoring it");
            return;
        }
    }
    if (j.contains("seed_hash")) fromHex(j.value("seed_hash", ""), job->seed);
    if (job->seed.size() != 32) {
        log::warn(kTag, "Job without a valid seed_hash; RandomX requires one");
        return;
    }
    job->height = j.value("height", uint64_t(0));
    job->nonceOffset = 39;

    uint64_t t64;
    if (target.size() == 4) {
        uint32_t t32 = uint32_t(target[0]) | uint32_t(target[1]) << 8 | uint32_t(target[2]) << 16 |
                       uint32_t(target[3]) << 24;
        if (t32 == 0) t32 = 1;
        t64 = 0xFFFFFFFFFFFFFFFFULL / (0xFFFFFFFFULL / t32);
    } else {
        t64 = 0;
        for (int i = 7; i >= 0; --i) t64 = (t64 << 8) | target[i];
    }
    if (t64 == 0) t64 = 1;
    job->difficulty = double(0xFFFFFFFFFFFFFFFFULL) / double(t64);
    job->target.w = {~0ULL, ~0ULL, ~0ULL, t64 - 1};

    // Nicehash-style pools reserve the top nonce byte for themselves.
    if (pool_.nicehash) {
        job->nonceFixed = uint32_t(job->blob[42]) << 24;
        job->nonceMask = 0x00FFFFFF;
    }
    if (ev_.onJob) ev_.onJob(job);
}

void StratumClient::resolvePending(const json& msg) {
    if (!msg.contains("id") || !msg["id"].is_number()) return;
    auto it = pending_.find(msg["id"].get<uint64_t>());
    if (it == pending_.end()) return;
    Pending p = it->second;
    pending_.erase(it);

    std::string err = errorText(msg);
    bool accepted = false;
    const json& r = msg.value("result", json());
    if (err.empty()) {
        if (r.is_boolean()) accepted = r.get<bool>();
        else if (r.is_object()) accepted = toLower(r.value("status", "")) == "ok";
        if (!accepted && err.empty()) err = "rejected";
    }
    if (ev_.onResult) ev_.onResult(accepted, err, p.difficulty, nowMs() - p.sentMs);
}

}  // namespace axm
