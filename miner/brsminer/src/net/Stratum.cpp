#include "net/Stratum.h"

#include <atomic>
#include <cstring>

#include "Log.h"

namespace brs {

using nlohmann::json;

namespace {

const std::string kAgent = std::string("BRSMiner/") + BRS_VERSION;

std::string errorText(const json& msg) {
    if (!msg.contains("error") || msg["error"].is_null()) return "";
    const json& e = msg["error"];
    if (e.is_string()) return e.get<std::string>();
    if (e.is_object()) return e.value("message", e.dump());
    if (e.is_array() && e.size() >= 2 && e[1].is_string()) return e[1].get<std::string>();
    return e.dump();
}

uint32_t parseBeHex32(const std::string& hex, bool& ok) {
    Bytes b;
    ok = fromHex(hex, b) && b.size() == 4;
    if (!ok) return 0;
    return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
}

void putLe32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

std::string hexBe32(uint32_t v) {
    uint8_t b[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    return toHex(b, 4);
}

// ---------------------------------------------------------------------------
// Bitcoin-style stratum v1 (yespower / yescrypt families)
// ---------------------------------------------------------------------------
class BitcoinStratum : public StratumClient {
public:
    using StratumClient::StratumClient;

    bool start() override {
        if (!send({{"id", kSubscribeId}, {"method", "mining.subscribe"}, {"params", {kAgent}}})) return false;
        return true;
    }

    void handle(const json& msg) override {
        if (msg.contains("method") && msg["method"].is_string()) {
            handleMethod(msg["method"].get<std::string>(), msg.value("params", json::array()));
            return;
        }
        uint64_t id = msg.contains("id") && msg["id"].is_number() ? msg["id"].get<uint64_t>() : 0;
        if (id == kSubscribeId) {
            onSubscribe(msg);
        } else if (id == kAuthorizeId) {
            if (msg.value("result", json()).is_boolean() && msg["result"].get<bool>()) {
                ready_ = true;
                log::notice(tag(), "Authorized as " + user());
            } else {
                std::string err = errorText(msg);
                if (ev_.onFatal) ev_.onFatal("authorization failed" + (err.empty() ? "" : ": " + err));
            }
        } else if (id == kExtranonceId) {
            // Many pools reply with an error if unsupported; that's fine.
        } else {
            resolvePending(msg);
        }
    }

    bool submit(const Share& s) override {
        uint64_t id = nextId_++;
        pending_[id] = {s.difficulty, nowMs()};
        return send({{"id", id},
                     {"method", "mining.submit"},
                     {"params", {user(), s.jobId, s.extranonce2, s.ntime, hexBe32(s.nonce)}}});
    }

    std::shared_ptr<Job> regenerate() override { return haveTemplate_ ? buildJob() : nullptr; }

private:
    static constexpr uint64_t kSubscribeId = 1, kAuthorizeId = 2, kExtranonceId = 3;

    std::string extranonce1_;
    size_t extranonce2Size_ = 4;
    uint64_t extranonce2Counter_ = 0;
    double difficulty_ = 1;

    bool haveTemplate_ = false;
    std::string jobId_, prevHash_, coinb1_, coinb2_, version_, nbits_, ntime_;
    std::vector<std::string> branches_;

    std::string tag() const { return "pool#" + std::to_string(block_.index); }

    std::string user() const { return pool_.worker.empty() ? pool_.wallet : pool_.wallet + "." + pool_.worker; }

    void onSubscribe(const json& msg) {
        const json& r = msg.value("result", json());
        if (!r.is_array() || r.size() < 3 || !r[1].is_string()) {
            if (ev_.onFatal) ev_.onFatal("bad mining.subscribe response: " + msg.dump());
            return;
        }
        extranonce1_ = r[1].get<std::string>();
        extranonce2Size_ = r[2].get<size_t>();
        if (extranonce2Size_ == 0 || extranonce2Size_ > 16) extranonce2Size_ = 4;
        if (!cfg_.disableExtranonceSubscribe)
            send({{"id", kExtranonceId}, {"method", "mining.extranonce.subscribe"}, {"params", json::array()}});
        send({{"id", kAuthorizeId}, {"method", "mining.authorize"}, {"params", {user(), pool_.password}}});
    }

    void handleMethod(const std::string& method, const json& params) {
        if (method == "mining.set_difficulty") {
            if (params.is_array() && !params.empty() && params[0].is_number()) {
                // Applies from the next mining.notify, as in the reference stratum behaviour.
                difficulty_ = params[0].get<double>();
                log::info(tag(), "Pool difficulty set to " + std::to_string(difficulty_));
            }
        } else if (method == "mining.notify") {
            onNotify(params);
        } else if (method == "mining.set_extranonce") {
            if (params.is_array() && params.size() >= 2) {
                extranonce1_ = params[0].get<std::string>();
                extranonce2Size_ = params[1].get<size_t>();
                log::info(tag(), "Extranonce changed to " + extranonce1_);
            }
        } else if (method == "client.reconnect") {
            if (ev_.onReconnectRequest) ev_.onReconnectRequest();
        } else if (method == "client.show_message") {
            if (params.is_array() && !params.empty()) log::notice(tag(), "Pool message: " + params[0].dump());
        } else if (method == "client.get_version") {
            // The request carries an id we must echo; not available here, ignore.
        }
    }

    void onNotify(const json& p) {
        if (!p.is_array() || p.size() < 9) {
            log::warn(tag(), "Malformed mining.notify");
            return;
        }
        jobId_ = p[0].get<std::string>();
        prevHash_ = p[1].get<std::string>();
        coinb1_ = p[2].get<std::string>();
        coinb2_ = p[3].get<std::string>();
        branches_.clear();
        for (const auto& b : p[4]) branches_.push_back(b.get<std::string>());
        version_ = p[5].get<std::string>();
        nbits_ = p[6].get<std::string>();
        ntime_ = p[7].get<std::string>();
        haveTemplate_ = true;
        if (auto job = buildJob()) {
            if (ev_.onJob) ev_.onJob(job);
        }
    }

    std::shared_ptr<Job> buildJob() {
        std::string en2;
        {
            uint64_t c = extranonce2Counter_++;
            Bytes b(extranonce2Size_, 0);
            for (size_t i = 0; i < b.size() && i < 8; ++i) b[i] = uint8_t(c >> (8 * i));
            en2 = toHex(b);
        }
        Bytes coinbase, tmp;
        if (!fromHex(coinb1_ + extranonce1_ + en2 + coinb2_, coinbase)) {
            log::warn(tag(), "Bad coinbase hex in job " + jobId_);
            return nullptr;
        }
        uint8_t root[32];
        sha256d(coinbase.data(), coinbase.size(), root);
        for (const auto& br : branches_) {
            Bytes b;
            if (!fromHex(br, b) || b.size() != 32) {
                log::warn(tag(), "Bad merkle branch in job " + jobId_);
                return nullptr;
            }
            uint8_t buf[64];
            std::memcpy(buf, root, 32);
            std::memcpy(buf + 32, b.data(), 32);
            sha256d(buf, 64, root);
        }
        Bytes prev;
        bool okV, okB, okT;
        uint32_t version = parseBeHex32(version_, okV);
        uint32_t nbits = parseBeHex32(nbits_, okB);
        uint32_t ntime = parseBeHex32(ntime_, okT);
        if (!fromHex(prevHash_, prev) || prev.size() != 32 || !okV || !okB || !okT) {
            log::warn(tag(), "Malformed header fields in job " + jobId_);
            return nullptr;
        }

        auto job = newJob();
        job->jobId = jobId_;
        job->blob.assign(80, 0);
        putLe32(&job->blob[0], version);
        for (int w = 0; w < 8; ++w)  // stratum sends prevhash with each 32-bit word byte-swapped
            for (int i = 0; i < 4; ++i) job->blob[4 + w * 4 + i] = prev[w * 4 + (3 - i)];
        std::memcpy(&job->blob[36], root, 32);
        putLe32(&job->blob[68], ntime);
        putLe32(&job->blob[72], nbits);
        job->nonceOffset = 76;
        job->difficulty = difficulty_;
        job->diffFactor = factor();
        job->target = targetFromDifficulty(difficulty_, job->diffFactor);
        job->extranonce2 = en2;
        job->ntime = ntime_;
        return job;
    }
};

// ---------------------------------------------------------------------------
// CryptoNote-style JSON-RPC (RandomX family)
// ---------------------------------------------------------------------------
class CryptoNoteStratum : public StratumClient {
public:
    using StratumClient::StratumClient;

    bool start() override {
        json params = {{"login", pool_.wallet}, {"pass", pool_.password}, {"agent", kAgent}, {"algo", {"rx/0"}}};
        if (!pool_.worker.empty()) params["rigid"] = pool_.worker;
        return send({{"id", kLoginId}, {"jsonrpc", "2.0"}, {"method", "login"}, {"params", params}});
    }

    void handle(const json& msg) override {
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
            log::notice(tag(), "Logged in as " + pool_.wallet.substr(0, 12) + "...");
            if (r.contains("job")) onJob(r["job"]);
        } else if (keepaliveIds_.erase(id)) {
            // keepalived ack
        } else {
            resolvePending(msg);
        }
    }

    bool submit(const Share& s) override {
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

    void keepalive() override {
        if (!ready_) return;
        uint64_t id = nextId_++;
        keepaliveIds_[id] = true;
        send({{"id", id}, {"jsonrpc", "2.0"}, {"method", "keepalived"}, {"params", {{"id", sessionId_}}}});
    }

private:
    static constexpr uint64_t kLoginId = 1;
    std::string sessionId_;
    std::map<uint64_t, bool> keepaliveIds_;

    std::string tag() const { return "pool#" + std::to_string(block_.index); }

    void onJob(const json& j) {
        if (!j.is_object()) return;
        auto job = newJob();
        job->jobId = j.value("job_id", "");
        Bytes target;
        if (!fromHex(j.value("blob", ""), job->blob) || job->blob.size() < 43 ||
            !fromHex(j.value("target", ""), target) || (target.size() != 4 && target.size() != 8)) {
            log::warn(tag(), "Malformed job from pool: " + j.dump());
            return;
        }
        if (j.contains("seed_hash")) fromHex(j.value("seed_hash", ""), job->seed);
        if (job->seed.size() != 32) {
            log::warn(tag(), "Job without a valid seed_hash; RandomX requires one");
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
        job->diffFactor = 1;

        // Nicehash-style pools reserve the top nonce byte for themselves.
        if (pool_.nicehash) {
            job->nonceFixed = uint32_t(job->blob[42]) << 24;
            job->nonceMask = 0x00FFFFFF;
        }
        if (ev_.onJob) ev_.onJob(job);
    }
};

// ---------------------------------------------------------------------------
// Quantus (QPoW): JSON-RPC login / job / submit with a 64-byte nonce
// ---------------------------------------------------------------------------
class QuantusStratum : public StratumClient {
public:
    using StratumClient::StratumClient;

    bool start() override {
        std::string login = pool_.worker.empty() ? pool_.wallet : pool_.wallet + "." + pool_.worker;
        return send({{"id", kLoginId},
                     {"jsonrpc", "2.0"},
                     {"method", "login"},
                     {"params", {{"login", login}, {"pass", pool_.password}, {"agent", kAgent}}}});
    }

    void handle(const json& msg) override {
        if (msg.contains("method") && msg["method"].is_string()) {
            if (msg["method"] == "job" && msg.contains("params")) {
                const json& p = msg["params"];
                onJob(p.contains("job") ? p["job"] : p);
            }
            return;
        }
        uint64_t id = msg.contains("id") && msg["id"].is_number() ? msg["id"].get<uint64_t>() : 0;
        if (id == kLoginId) {
            std::string err = errorText(msg);
            const json& r = msg.value("result", json());
            if (!err.empty() || !r.is_object() || !r.contains("id")) {
                if (ev_.onFatal) ev_.onFatal("login failed" + (err.empty() ? "" : ": " + err));
                return;
            }
            sessionId_ = r["id"].is_string() ? r["id"].get<std::string>() : r["id"].dump();
            ready_ = true;
            log::notice(tag(), "Logged in as " + pool_.wallet.substr(0, 12) + "...");
            if (r.contains("job") && !r["job"].is_null()) onJob(r["job"]);
        } else if (keepaliveIds_.erase(id)) {
        } else {
            resolvePending(msg);
        }
    }

    bool submit(const Share& s) override {
        uint64_t id = nextId_++;
        pending_[id] = {s.difficulty, nowMs()};
        return send({{"id", id},
                     {"jsonrpc", "2.0"},
                     {"method", "submit"},
                     {"params", {{"id", sessionId_}, {"job_id", s.jobId}, {"nonce", toHex(s.nonceBytes)},
                                 {"result", toHex(s.result)}}}});
    }

    void keepalive() override {
        if (!ready_) return;
        uint64_t id = nextId_++;
        keepaliveIds_[id] = true;
        send({{"id", id}, {"jsonrpc", "2.0"}, {"method", "keepalived"}, {"params", {{"id", sessionId_}}}});
    }

private:
    static constexpr uint64_t kLoginId = 1;
    std::string sessionId_;
    std::map<uint64_t, bool> keepaliveIds_;

    std::string tag() const { return "pool#" + std::to_string(block_.index); }

    void onJob(const json& j) {
        if (!j.is_object()) return;
        auto job = newJob();
        job->jobId = j.contains("job_id") && j["job_id"].is_string() ? j["job_id"].get<std::string>() : "";
        if (job->jobId.empty() || !fromHex(j.value("mining_hash", ""), job->header) || job->header.size() != 32) {
            log::warn(tag(), "Malformed Quantus job: " + j.dump());
            return;
        }
        if (j.contains("extranonce") && j["extranonce"].is_string() &&
            (!fromHex(j["extranonce"].get<std::string>(), job->extranonce) || job->extranonce.size() > 24)) {
            log::warn(tag(), "Unusable extranonce in job " + job->jobId);
            return;
        }

        // Difficulty is authoritative: a JSON integer or a decimal string.
        std::string diff;
        if (j.contains("difficulty")) {
            const json& d = j["difficulty"];
            if (d.is_number_unsigned() || d.is_number_integer()) diff = std::to_string(d.get<uint64_t>());
            else if (d.is_number_float() && d.get<double>() >= 1) diff = std::to_string(uint64_t(d.get<double>()));
            else if (d.is_string()) diff = d.get<std::string>();
        }
        if (!diff.empty() && target512FromDifficulty(diff, job->target512)) {
            job->difficulty = std::strtod(diff.c_str(), nullptr);
        } else {
            // Fall back to a (possibly truncated) big-endian target.
            Bytes t;
            if (!fromHex(j.value("target", ""), t) || t.empty() || t.size() > 64) {
                log::warn(tag(), "Quantus job without a usable difficulty or target");
                return;
            }
            std::memset(job->target512, 0xff, 64);
            std::memcpy(job->target512, t.data(), t.size());
            job->difficulty = difficulty512(job->target512);
        }
        if (ev_.onJob) ev_.onJob(job);
    }
};

// ---------------------------------------------------------------------------
// Pearl object dialect (HeroMiners, Kryptex, LuckyPool, k1pool):
//   -> mining.authorize {wallet, worker, pass, agent}
//   <- mining.notify    {job_id, header (76 bytes), target (32 bytes BE), height, cert_version}
//   -> mining.submit    {job_id, plain_proof (base64 bincode), wallet, worker}
// ---------------------------------------------------------------------------
class PearlStratum : public StratumClient {
public:
    using StratumClient::StratumClient;

    bool start() override {
        return send({{"id", kAuthorizeId},
                     {"method", "mining.authorize"},
                     {"params",
                      {{"wallet", pool_.wallet}, {"worker", workerName()}, {"pass", pool_.password}, {"agent", kAgent}}}});
    }

    void handle(const json& msg) override {
        if (msg.contains("method") && msg["method"].is_string()) {
            const std::string m = msg["method"].get<std::string>();
            if (m == "mining.notify" && msg.contains("params")) onNotify(msg["params"]);
            else if (m == "mining.set_difficulty" && msg.contains("params")) onDifficulty(msg["params"]);
            return;
        }
        uint64_t id = msg.contains("id") && msg["id"].is_number() ? msg["id"].get<uint64_t>() : 0;
        if (id == kAuthorizeId) {
            const json& r = msg.value("result", json());
            std::string err = errorText(msg);
            if (!err.empty() || (r.is_boolean() && !r.get<bool>())) {
                if (ev_.onFatal) ev_.onFatal("authorization failed" + (err.empty() ? "" : ": " + err));
                return;
            }
            ready_ = true;
            log::notice(tag(), "Authorized as " + pool_.wallet.substr(0, 14) + "... (" + workerName() + ")");
        } else {
            resolvePending(msg);
        }
    }

    bool submit(const Share& s) override {
        uint64_t id = nextId_++;
        pending_[id] = {s.difficulty, nowMs()};
        return send({{"id", id},
                     {"method", "mining.submit"},
                     {"params",
                      {{"job_id", s.jobId}, {"plain_proof", s.payload}, {"wallet", pool_.wallet}, {"worker", workerName()}}}});
    }

private:
    static constexpr uint64_t kAuthorizeId = 1;
    double difficulty_ = 0;  // only used by pools that send mining.set_difficulty

    std::string tag() const { return "pool#" + std::to_string(block_.index); }
    std::string workerName() const { return pool_.worker.empty() ? "brsminer" : pool_.worker; }

    void onDifficulty(const json& p) {
        if (p.is_array() && !p.empty() && p[0].is_number()) difficulty_ = p[0].get<double>();
        else if (p.is_object() && p.contains("difficulty") && p["difficulty"].is_number())
            difficulty_ = p["difficulty"].get<double>();
    }

    void onNotify(const json& p) {
        if (!p.is_object()) {
            log::warn(tag(), "Unsupported Pearl notify format (positional arrays are the AlphaPool dialect)");
            return;
        }
        auto job = newJob();
        job->jobId = p.value("job_id", "");
        if (job->jobId.empty() || !fromHex(p.value("header", ""), job->header) || job->header.size() != 76) {
            log::warn(tag(), "Malformed Pearl job: " + p.dump().substr(0, 200));
            return;
        }
        job->certVersion = p.value("cert_version", 0u);
        if (job->certVersion == 0) {
            log::warn(tag(), "Pearl job without cert_version, ignoring");
            return;
        }
        Bytes target;
        if (fromHex(p.value("target", ""), target) && target.size() == 32) {
            std::memcpy(job->target512, target.data(), 32);
        } else {
            double d = p.contains("difficulty") && p["difficulty"].is_number() ? p["difficulty"].get<double>()
                                                                                : difficulty_;
            if (d <= 0) {
                log::warn(tag(), "Pearl job without a share target");
                return;
            }
            U256 t = targetFromDifficulty(d, 1.0);  // diff1 = 0xFFFF * 2^208
            uint8_t le[32];
            t.toLE(le);
            for (int i = 0; i < 32; ++i) job->target512[i] = le[31 - i];
        }
        uint8_t le[32];
        for (int i = 0; i < 32; ++i) le[i] = job->target512[31 - i];
        U256 t = U256::fromLE(le);
        job->difficulty = t.isZero() ? 0 : btcDiff1().toDouble() / t.toDouble();
        job->height = p.value("height", uint64_t(0));
        if (ev_.onJob) ev_.onJob(job);
    }
};

// ---------------------------------------------------------------------------
// Verus (VerusHash 2.2): Zcash-style stratum
//   <- mining.set_target [target, 256-bit big-endian hex]
//   <- mining.notify [job, version, prevhash, merkleroot, finalsaplingroot, time, bits, clean, solution]
//   -> mining.submit [user, job, time, nonce (after extranonce), compactsize + solution]
// ---------------------------------------------------------------------------
class VerusStratum : public StratumClient {
public:
    using StratumClient::StratumClient;

    bool start() override {
        return send({{"id", kSubscribeId},
                     {"method", "mining.subscribe"},
                     {"params", {kAgent, nullptr, pool_.host, std::to_string(pool_.port)}}});
    }

    void handle(const json& msg) override {
        if (msg.contains("method") && msg["method"].is_string()) {
            const std::string m = msg["method"].get<std::string>();
            const json params = msg.value("params", json::array());
            if (m == "mining.notify") onNotify(params);
            else if (m == "mining.set_target" && params.is_array() && !params.empty() && params[0].is_string())
                setTarget(params[0].get<std::string>());
            else if (m == "mining.set_extranonce" && params.is_array() && !params.empty() && params[0].is_string())
                fromHex(params[0].get<std::string>(), nonce1_);
            else if (m == "client.reconnect" && ev_.onReconnectRequest)
                ev_.onReconnectRequest();
            return;
        }
        uint64_t id = msg.contains("id") && msg["id"].is_number() ? msg["id"].get<uint64_t>() : 0;
        if (id == kSubscribeId) {
            const json& r = msg.value("result", json());
            if (!r.is_array() || r.size() < 2 || !r[1].is_string() || !fromHex(r[1].get<std::string>(), nonce1_) ||
                nonce1_.size() > 20) {
                if (ev_.onFatal) ev_.onFatal("bad mining.subscribe response: " + msg.dump());
                return;
            }
            send({{"id", kAuthorizeId}, {"method", "mining.authorize"}, {"params", {user(), pool_.password}}});
            if (!cfg_.disableExtranonceSubscribe)
                send({{"id", kExtranonceId}, {"method", "mining.extranonce.subscribe"}, {"params", json::array()}});
        } else if (id == kAuthorizeId) {
            const json& r = msg.value("result", json());
            if (r.is_boolean() && r.get<bool>()) {
                ready_ = true;
                log::notice(tag(), "Authorized as " + user());
            } else {
                std::string err = errorText(msg);
                if (ev_.onFatal) ev_.onFatal("authorization failed" + (err.empty() ? "" : ": " + err));
            }
        } else if (id != kExtranonceId) {
            resolvePending(msg);
        }
    }

    bool submit(const Share& s) override {
        uint64_t id = nextId_++;
        pending_[id] = {s.difficulty, nowMs()};
        return send({{"id", id},
                     {"method", "mining.submit"},
                     {"params", {user(), s.jobId, s.ntime, s.nonceHex, s.solutionHex}}});
    }

private:
    static constexpr uint64_t kSubscribeId = 1, kAuthorizeId = 2, kExtranonceId = 3;
    Bytes nonce1_;
    U256 target_ = defaultTarget();

    std::string tag() const { return "pool#" + std::to_string(block_.index); }
    std::string user() const { return pool_.worker.empty() ? pool_.wallet : pool_.wallet + "." + pool_.worker; }

    static U256 defaultTarget() {  // Verus powLimit, used until the pool sends a target
        U256 t;
        t.w = {0x0f0f0f0f0f0f0f0fULL, 0x0f0f0f0f0f0f0f0fULL, 0x0f0f0f0f0f0f0f0fULL, 0x0f0f0f0f0f0f0f0fULL};
        return t;
    }

    void setTarget(const std::string& hex) {
        Bytes be;
        if (!fromHex(hex, be) || be.size() != 32) {
            log::warn(tag(), "Ignoring malformed target " + hex);
            return;
        }
        uint8_t le[32];
        for (int i = 0; i < 32; ++i) le[i] = be[31 - i];
        target_ = U256::fromLE(le);
        log::info(tag(), "Target set to " + hex.substr(0, 16) + "...");
    }

    void onNotify(const json& p) {
        if (!p.is_array() || p.size() < 9) {
            log::warn(tag(), "Unsupported mining.notify (expected 9 params with a solution template)");
            return;
        }
        for (int i : {0, 1, 2, 3, 4, 5, 6, 8})
            if (!p[i].is_string()) {
                log::warn(tag(), "Malformed mining.notify");
                return;
            }
        auto job = newJob();
        job->jobId = p[0].get<std::string>();
        Bytes header;
        std::string hex = p[1].get<std::string>() + p[2].get<std::string>() + p[3].get<std::string>() +
                          p[4].get<std::string>() + p[5].get<std::string>() + p[6].get<std::string>();
        // Pools may send only the leading part of the 1344-byte solution; the rest is zero.
        if (!fromHex(hex, header) || header.size() != 108 || !fromHex(p[8].get<std::string>(), job->solution) ||
            job->solution.empty() || job->solution.size() > 1344) {
            log::warn(tag(), "Malformed Verus job " + job->jobId);
            return;
        }
        job->solution.resize(1344, 0);
        header.resize(140, 0);
        std::memcpy(header.data() + 108, nonce1_.data(), nonce1_.size());  // nNonce = extranonce || miner bytes
        job->blob = header;
        job->extranonce = nonce1_;
        job->ntime = p[5].get<std::string>();
        job->target = target_;
        // Verus pools' difficulty 1 is the target 0x0f0f0f * 2^232.
        U256 diff1;
        diff1.w[3] = 0x0f0f0f0000000000ULL;
        double t = target_.toDouble();
        job->difficulty = t > 0 ? diff1.toDouble() / t : 0;
        if (ev_.onJob) ev_.onJob(job);
    }
};

}  // namespace

uint64_t nextJobSeq() {
    static std::atomic<uint64_t> seq{1};
    return seq++;
}

std::shared_ptr<Job> StratumClient::newJob() const {
    auto job = std::make_shared<Job>();
    job->block = block_.index;
    job->seq = nextJobSeq();
    job->algo = block_.algo;
    job->protocol = block_.algo->protocol;
    return job;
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

std::unique_ptr<StratumClient> createStratumClient(Connection& conn, const PoolConfig& pool, const AlgoBlock& block,
                                                   const Config& cfg, StratumEvents events) {
    if (block.algo->protocol == Protocol::CryptoNote)
        return std::make_unique<CryptoNoteStratum>(conn, pool, block, cfg, std::move(events));
    if (block.algo->protocol == Protocol::VerusStratum)
        return std::make_unique<VerusStratum>(conn, pool, block, cfg, std::move(events));
    if (block.algo->protocol == Protocol::PearlObject)
        return std::make_unique<PearlStratum>(conn, pool, block, cfg, std::move(events));
    if (block.algo->protocol == Protocol::QuantusRpc)
        return std::make_unique<QuantusStratum>(conn, pool, block, cfg, std::move(events));
    return std::make_unique<BitcoinStratum>(conn, pool, block, cfg, std::move(events));
}

}  // namespace brs
