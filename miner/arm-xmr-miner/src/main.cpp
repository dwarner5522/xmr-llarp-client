// ARM-xmr-miner - RandomX (Monero) CPU miner for ARM64 single-board computers
// such as the Orange Pi 5 (Rockchip RK3588/RK3588S). Derived from BRSMiner.

#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "Api.h"
#include "Config.h"
#include "Log.h"
#include "Miner.h"
#include "Platform.h"
#include "PoolManager.h"
#include "Setup.h"
#include "hash/RandomXHasher.h"
#include "net/Socket.h"
#include "net/Stratum.h"

using namespace axm;

namespace {

std::atomic<bool> g_stop{false};
std::atomic<bool> g_restart{false};
std::mutex g_reasonMutex;
std::string g_restartReason;

void onSignal(int) { g_stop = true; }

void requestRestart(const std::string& reason) {
    {
        std::lock_guard<std::mutex> lock(g_reasonMutex);
        g_restartReason = reason;
    }
    g_restart = true;
}

std::string mib(uint64_t bytes) { return std::to_string(bytes >> 20) + " MB"; }

std::string cpuLine() {
    const auto& c = platform::cpu();
    std::string s = (c.board.empty() ? "" : c.board + " | ") + c.brand + " | " + std::to_string(c.logical) +
                    " threads | " + c.arch + " | AES " + (c.aes ? "yes" : "no");
    if (c.l3Bytes) s += " | L3 " + mib(c.l3Bytes);
    return s;
}

// Current clock of each core type, e.g. "Cortex-A76 2256 MHz, Cortex-A55 1800 MHz".
std::string clockLine() {
    std::map<std::string, uint32_t> perType;
    std::vector<std::string> order;
    for (int id : platform::cpu().preferredOrder) {
        for (const auto& k : platform::cpu().cores) {
            if (k.id != id) continue;
            uint32_t khz = platform::currentKhz(id);
            if (!perType.count(k.name)) order.push_back(k.name);
            perType[k.name] = std::max(perType[k.name], khz);
        }
    }
    std::string s;
    for (const auto& n : order) {
        if (!perType[n]) continue;
        s += (s.empty() ? "" : ", ") + n + " " + std::to_string(perType[n] / 1000) + " MHz";
    }
    return s;
}

void listDevices() {
    const auto& c = platform::cpu();
    std::printf("Board:   %s\n", c.board.empty() ? "(unknown)" : c.board.c_str());
    if (!c.soc.empty()) std::printf("SoC:     %s\n", c.soc.c_str());
    std::printf("CPU:     %s (%s), AES %s%s\n", c.brand.c_str(), c.arch.c_str(), c.aes ? "yes" : "no",
                c.bigLittle ? ", big.LITTLE" : "");
    std::printf("\n%-5s %-14s %-5s %-9s %-8s %-8s %s\n", "CPU", "CORE", "TYPE", "CAPACITY", "MAX MHz", "CUR MHz",
                "L2");
    for (const auto& k : c.cores) {
        std::printf("%-5d %-14s %-5s %-9s %-8u %-8u %s\n", k.id, k.name.c_str(), k.big ? "big" : "LITTLE",
                    k.capacity ? std::to_string(k.capacity).c_str() : "-", k.maxKhz / 1000,
                    platform::currentKhz(k.id) / 1000, k.l2Bytes ? (std::to_string(k.l2Bytes >> 10) + " KB").c_str() : "-");
    }
    std::string order;
    for (int id : c.preferredOrder) order += (order.empty() ? "" : ",") + std::to_string(id);
    std::printf("\nThread placement order: %s\n", order.c_str());
    if (c.l3Bytes) std::printf("L3 cache: %s\n", mib(c.l3Bytes).c_str());

    auto m = platform::memory();
    std::printf("\nMemory:  %s total, %s available\n", mib(m.totalBytes).c_str(), mib(m.availableBytes).c_str());
    std::printf("Huge pages: %llu total, %llu free (%s each)", (unsigned long long)m.hugePagesTotal,
                (unsigned long long)m.hugePagesFree, (std::to_string(m.hugePageBytes >> 10) + " KB").c_str());
    if (m.hugePageBytes && m.hugePagesFree * m.hugePageBytes < (2400ULL << 20))
        std::printf("  -> for full speed: sudo sysctl -w vm.nr_hugepages=1280");
    std::printf("\nTransparent huge pages: %s\n", m.thp.empty() ? "unknown" : m.thp.c_str());
    if (m.totalBytes && m.totalBytes < (3500ULL << 20))
        std::printf("WARNING: less than 4 GB RAM; the 2 GB RandomX dataset may not fit (light mode is ~10x slower)\n");

    auto sens = platform::sensors();
    std::printf("\nThermal sensors:%s\n", sens.empty() ? " none found" : "");
    for (const auto& s : sens) std::printf("  %-22s %6.1f C\n", s.name.c_str(), s.milliC / 1000.0);
    std::printf("\nRandomX: %s\n", RandomXHasher::describe().c_str());
}

bool validate(const Config& cfg, std::string& err) {
    if (cfg.pools.empty()) {
        err = "no pool given (use --pool and --wallet, --benchmark, or --setup)";
        return false;
    }
    for (const auto& p : cfg.pools) {
        if (p.wallet.empty()) {
            err = "missing --wallet for pool " + p.url();
            return false;
        }
    }
    return true;
}

// Offline benchmark: a fixed job that never produces shares.
class BenchmarkSource : public JobSource {
public:
    BenchmarkSource() {
        job_ = std::make_shared<Job>();
        job_->seq = nextJobSeq();
        job_->jobId = "benchmark";
        job_->blob.assign(76, 0x42);
        job_->seed.assign(32, 0x5a);
        job_->target.w = {0, 0, 0, 0};
    }
    std::shared_ptr<Job> currentJob() const override { return job_; }
    void submit(const Share&) override {}

private:
    std::shared_ptr<Job> job_;
};

int runBenchmark(const Config& cfg) {
    log::notice("bench", "Benchmark: " + std::to_string(cfg.benchmarkSeconds) + " s after the dataset is built");
    BenchmarkSource source;
    std::atomic<uint64_t> version{0};
    Miner miner(cfg, source, version);
    std::string err;
    if (!miner.start(err)) {
        log::error("bench", err);
        return 1;
    }
    uint64_t t0 = nowMs();
    while (!g_stop && miner.totalHashes() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (g_stop) return 1;
    log::info("bench", "Dataset + VM setup took " + std::to_string(nowMs() - t0) + " ms; " +
                           RandomXHasher::describe());
    std::this_thread::sleep_for(std::chrono::seconds(3));  // warm-up
    uint64_t h0 = miner.totalHashes(), s0 = nowMs();
    miner.sample();
    uint64_t lastPrint = s0;
    while (!g_stop && nowMs() - s0 < uint64_t(cfg.benchmarkSeconds) * 1000) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        miner.sample();
        if (nowMs() - lastPrint >= 10000) {
            lastPrint = nowMs();
            int t = platform::cpuTemperature();
            log::info("bench", formatHashrate(miner.totalHashrate(10)) + " (10s)" +
                                   (t >= 0 ? " | " + std::to_string(t) + " C" : "") + " | " + clockLine());
        }
    }
    double secs = double(nowMs() - s0) / 1000.0;
    double total = double(miner.totalHashes() - h0) / secs;
    std::map<std::string, std::pair<int, double>> perCore;
    for (const auto& t : miner.threads()) {
        auto& e = perCore[t.core.empty() ? "unbound" : t.core];
        e.first++;
        e.second += t.hashrate60s;
    }
    miner.stop();
    RandomXHasher::releaseShared();
    log::notice("bench", "Result: " + formatHashrate(total) + " over " + std::to_string(int(secs)) + " s with " +
                             std::to_string(miner.threadCount()) + " thread(s)");
    for (const auto& [name, e] : perCore)
        log::info("bench", "  " + std::to_string(e.first) + "x " + name + ": " + formatHashrate(e.second) + " (" +
                               formatHashrate(e.second / e.first) + " per thread)");
    return 0;
}

nlohmann::json buildStats(const Config& cfg, const PoolManager& pool, const Miner& miner, uint64_t startMs) {
    using nlohmann::json;
    json j;
    j["miner"] = "ARM-xmr-miner";
    j["version"] = AXM_VERSION;
    j["algorithm"] = "rx/0";
    j["rig_name"] = cfg.apiRigName;
    j["uptime"] = (nowMs() - startMs) / 1000;
    j["paused"] = miner.paused();
    j["hashrate"] = {{"total_10s", miner.totalHashrate(10)},
                     {"total_60s", miner.totalHashrate(60)},
                     {"total_15m", miner.totalHashrate(900)}};
    PoolStats s = pool.stats();
    j["pool"] = {{"url", s.poolUrl},
                 {"connected", s.connected},
                 {"difficulty", s.difficulty},
                 {"height", s.height},
                 {"latency_ms", s.avgLatencyMs},
                 {"tls_fingerprint", s.tlsFingerprint},
                 {"shares", {{"accepted", s.accepted}, {"rejected", s.rejected}, {"stale", s.stale}}}};
    json threads = json::array();
    for (const auto& t : miner.threads()) {
        threads.push_back({{"id", t.id},
                           {"cpu", t.cpu},
                           {"core", t.core},
                           {"mhz", t.cpu >= 0 ? platform::currentKhz(t.cpu) / 1000 : 0},
                           {"active", t.active},
                           {"hashrate_10s", t.hashrate10s},
                           {"hashrate_60s", t.hashrate60s},
                           {"hashes", t.hashes}});
    }
    const auto& c = platform::cpu();
    j["cpu"] = {{"board", c.board},
                {"brand", c.brand},
                {"arch", c.arch},
                {"temperature", platform::cpuTemperature()},
                {"threads", miner.threadCount()},
                {"thread_list", threads}};
    json sens = json::array();
    for (const auto& se : platform::sensors()) sens.push_back({{"name", se.name}, {"celsius", se.milliC / 1000.0}});
    j["sensors"] = sens;
    j["randomx"] = {{"mode", RandomXHasher::describe()}};
    return j;
}

void printSummary(const PoolManager& pool, const Miner& miner) {
    PoolStats s = pool.stats();
    int t = platform::cpuTemperature();
    log::notice("stats", "rx/0: " + formatHashrate(miner.totalHashrate(10)) + " (10s) " +
                             formatHashrate(miner.totalHashrate(60)) + " (60s) " +
                             formatHashrate(miner.totalHashrate(900)) + " (15m) | shares " +
                             std::to_string(s.accepted) + " accepted, " + std::to_string(s.rejected) + " rejected, " +
                             std::to_string(s.stale) + " stale | " +
                             (s.connected ? s.poolUrl : std::string("disconnected")));
    std::string hw = clockLine();
    if (t >= 0) hw = std::to_string(t) + " C" + (hw.empty() ? "" : " | " + hw);
    if (miner.paused()) hw += " | PAUSED (temperature)";
    if (!hw.empty()) log::info("stats", "  " + hw);
    if (log::extended()) {
        for (const auto& th : miner.threads())
            log::info("stats", "  thread " + std::to_string(th.id) + " cpu " + std::to_string(th.cpu) + " " +
                                   th.core + ": " + formatHashrate(th.hashrate10s));
    }
}

std::string g_argv0 = "arm-xmr-miner";

[[noreturn]] void reexec(const Config& cfg) {
    std::vector<char*> argv;
    static std::string self = "/proc/self/exe";
    argv.push_back(const_cast<char*>(g_argv0.c_str()));
    for (const auto& a : cfg.originalArgs) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    setenv("AXM_RESTARTED", "1", 1);  // keeps the log file on restart (mode 0 would truncate it)
    execv(self.c_str(), argv.data());
    std::perror("execv");
    _exit(1);
}

}  // namespace

int main(int argc, char** argv) {
    Config cfg;
    std::string err;
    g_argv0 = argv[0];
    if (!parseCommandLine(argc, argv, cfg, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }
    if (cfg.help) { printUsage(); return 0; }
    if (cfg.version) { std::printf("ARM-xmr-miner %s (RandomX rx/0, 0%% dev fee)\n", AXM_VERSION); return 0; }
    if (cfg.listDevices) { listDevices(); return 0; }
    if (cfg.selfTest) return RandomXHasher::selfTest() ? 0 : 1;
    if (cfg.setup) return runSetup();
    if (argc == 1) { printUsage(); return 1; }

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGPIPE, SIG_IGN);

    if (cfg.benchmarkSeconds > 0) {
        log::setExtended(cfg.extendedLog);
        log::info("cpu", cpuLine());
        return runBenchmark(cfg);
    }
    if (!validate(cfg, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }

    if (cfg.background) {
        platform::daemonize();
        log::setConsole(false);
    }
    log::setExtended(cfg.extendedLog);
    int logMode = (cfg.logFileMode == 0 && getenv("AXM_RESTARTED")) ? 1 : cfg.logFileMode;
    if (!cfg.logFile.empty() && !log::openFile(cfg.logFile, logMode))
        std::fprintf(stderr, "Warning: cannot open log file %s\n", cfg.logFile.c_str());
    platform::setConsoleTitle(cfg.consoleTitle.empty() ? "ARM-xmr-miner" : cfg.consoleTitle);

    log::notice("axm", std::string("ARM-xmr-miner ") + AXM_VERSION + " - RandomX (rx/0), developer fee 0.00%");
    log::info("cpu", cpuLine());
    {
        auto m = platform::memory();
        log::info("mem", mib(m.totalBytes) + " RAM, " + mib(m.availableBytes) + " available | huge pages " +
                             std::to_string(m.hugePagesFree) + "/" + std::to_string(m.hugePagesTotal) +
                             " free | THP " + (m.thp.empty() ? "unknown" : m.thp));
        if (m.totalBytes && m.totalBytes < (3500ULL << 20))
            log::warn("mem", "Less than 4 GB RAM: the 2 GB RandomX dataset may not fit (light mode is ~10x slower)");
    }
    if (cfg.dnsOverHttps >= 0) log::info("net", std::string("DNS-over-HTTPS via ") + dohProviderName(cfg.dnsOverHttps));

    platform::setProcessPriority(cfg.minerPriority);

    if (!cfg.startupScript.empty()) {
        log::info("axm", "Running startup script " + cfg.startupScript);
        int rc = platform::runScript(cfg.startupScript);
        if (rc != 0) log::warn("axm", "Startup script exited with status " + std::to_string(rc));
    }

    std::atomic<uint64_t> jobVersion{0};
    PoolManager pool(cfg, jobVersion);
    pool.onRestartRequest = requestRestart;

    Miner miner(cfg, pool, jobVersion);
    if (!miner.start(err)) {
        log::error("axm", err);
        return 1;
    }
    pool.start();

    const uint64_t startMs = nowMs();
    std::unique_ptr<ApiServer> api;
    if (cfg.apiEnable) {
        ApiServer::Handlers h;
        h.stats = [&] { return buildStats(cfg, pool, miner, startMs); };
        h.restartMiner = [] { requestRestart("API request"); };
        h.rebootRig = [] { platform::systemReboot(); };
        h.shutdownRig = [] { platform::systemShutdown(); };
        api = std::make_unique<ApiServer>(cfg, h);
        if (!api->start(err)) {
            log::error("api", err);
            api.reset();
        }
    }

    uint64_t lastSummary = nowMs(), lastTempCheck = 0;
    while (!g_stop && !g_restart) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        miner.sample();
        uint64_t now = nowMs();

        if (now - lastSummary >= 30000) {
            lastSummary = now;
            printSummary(pool, miner);
        }
        if (!cfg.disableWorkerWatchdog && miner.maxStallMs() > 120000) {
            log::error("watchdog", "A worker thread stopped responding");
            requestRestart("worker watchdog");
        }
        if (cfg.maxNoShareSent > 0) {
            uint64_t last = std::max(startMs, pool.stats().lastAcceptedMs);
            if (now - last > uint64_t(cfg.maxNoShareSent) * 1000)
                requestRestart("no accepted share for " + std::to_string(cfg.maxNoShareSent) + " s");
        }
        if ((cfg.pauseTemperature > 0 || cfg.shutdownTemperature > 0) && now - lastTempCheck >= 2000) {
            lastTempCheck = now;
            int t = platform::cpuTemperature();
            if (cfg.shutdownTemperature > 0 && t >= cfg.shutdownTemperature) {
                log::error("temp", "SoC temperature " + std::to_string(t) +
                                       " C reached --shutdown-temperature, shutting down the system");
                platform::systemShutdown();
                g_stop = true;
            } else if (cfg.pauseTemperature > 0 && t >= 0) {
                if (!miner.paused() && t >= cfg.pauseTemperature) {
                    log::warn("temp", "SoC at " + std::to_string(t) + " C, pausing mining until it cools to " +
                                          std::to_string(cfg.pauseTemperature - 5) + " C");
                    miner.setPaused(true);
                } else if (miner.paused() && t <= cfg.pauseTemperature - 5) {
                    log::notice("temp", "SoC cooled to " + std::to_string(t) + " C, resuming");
                    miner.setPaused(false);
                }
            }
        }
    }

    if (g_restart) {
        std::lock_guard<std::mutex> lock(g_reasonMutex);
        log::warn("axm", "Restarting miner: " + g_restartReason);
    } else {
        log::info("axm", "Shutting down");
    }

    if (g_restart && cfg.forcedShutdown) reexec(cfg);
    if (api) api->stop();
    pool.stop();
    miner.stop();
    RandomXHasher::releaseShared();
    if (g_restart) reexec(cfg);
    return 0;
}
