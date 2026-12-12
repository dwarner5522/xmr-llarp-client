// BRSMiner - multi-algorithm CPU cryptocurrency miner with no developer fee.

#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "Algorithms.h"
#include "Api.h"
#include "Config.h"
#include "Gpu.h"
#include "Log.h"
#include "Miner.h"
#include "HugePages.h"
#include "Msr.h"
#include "PearlTune.h"
#include "Platform.h"
#include "PoolManager.h"
#include "Setup.h"
#include "gpu/CudaBackend.h"
#include "gpu/GpuMiner.h"
#include "net/Socket.h"

using namespace brs;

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

void printAlgorithms() {
    std::printf("%-22s %-8s %-4s %-6s %-6s %-6s %s\n", "ALGORITHM", "DEV FEE", "CPU", "GPU-NV", "GPU-AMD",
                "GPU-INT", "BRSMINER STATUS");
    int ready = 0;
    for (const auto& a : algorithms()) {
        std::string status;
        if (a.cpuAndGpu() && cuda::compiledIn()) {
            status = "ready (CPU, NVIDIA GPU)";
            ++ready;
        } else if (a.cpuMineable()) {
            status = "ready (CPU)";
            ++ready;
        } else if (a.gpuMineable()) {
            status = cuda::compiledIn() ? "ready (NVIDIA GPU)" : "NVIDIA GPU (build without CUDA)";
            ready += cuda::compiledIn() ? 1 : 0;
        } else {
            status = a.cpu ? "not implemented yet" : "GPU-only, not implemented yet";
        }
        std::printf("%-22s %6.2f%%  %-4s %-6s %-7s %-7s %s\n", a.name.c_str(), a.devFee(), a.cpu ? "yes" : "-",
                    a.gpuNvidia ? "yes" : "-", a.gpuAmd ? "yes" : "-", a.gpuIntel ? "yes" : "-", status.c_str());
    }
    std::printf("\n%zu algorithms listed, %d mineable in this build. Developer fee: 0.00%% on every algorithm.\n",
                algorithms().size(), ready);
}

bool validate(const Config& cfg, std::string& err) {
    if (cfg.blocks.empty()) {
        err = "no algorithm given (use --algorithm, or --setup to create a configuration)";
        return false;
    }
    for (const auto& b : cfg.blocks) {
        const AlgoInfo& a = *b.algo;
        if (a.impl == Impl::None) {
            err = "'" + a.name + "' is not implemented in this build yet (see --list-algorithms)";
            return false;
        }
        if (blockUsesGpu(b)) {
            // Device availability is checked when the GPU miner starts.
        } else if (b.device == Device::Gpu) {
            err = "'" + a.name + "' has no GPU implementation in this build; use --algorithm-cpu";
            return false;
        } else if (!a.cpuMineable()) {
            err = "'" + a.name + "' is GPU-only (use --algorithm or --algorithm-gpu)";
            return false;
        } else if (cfg.disableCpu) {
            err = "--disable-cpu is set but '" + a.name + "' is mined on the CPU";
            return false;
        }
        for (const auto& p : b.pools) {
            if (p.wallet.empty()) {
                err = "missing --wallet for pool " + p.url();
                return false;
            }
        }
    }
    return true;
}

nlohmann::json buildStats(const Config& cfg, const std::vector<std::unique_ptr<PoolManager>>& pools,
                          const Miner& miner, const GpuMiner& gpus, uint64_t startMs) {
    using nlohmann::json;
    json j;
    j["miner"] = "BRSMiner";
    j["version"] = BRS_VERSION;
    j["rig_name"] = cfg.apiRigName;
    j["dev_fee"] = 0.0;
    j["uptime"] = (nowMs() - startMs) / 1000;
    j["hashrate"] = {{"total_10s", miner.totalHashrate(10) + gpus.totalHashrate(10)},
                     {"total_60s", miner.totalHashrate(60) + gpus.totalHashrate(60)},
                     {"cpu_10s", miner.totalHashrate(10)},
                     {"cpu_60s", miner.totalHashrate(60)},
                     {"gpu_10s", gpus.totalHashrate(10)},
                     {"gpu_60s", gpus.totalHashrate(60)}};
    json algos = json::array();
    for (const auto& pm : pools) {
        const auto& b = pm->block();
        PoolStats s = pm->stats();
        algos.push_back({{"id", b.index},
                         {"name", b.algo->name},
                         {"dev_fee", b.algo->devFee()},
                         {"device", !blockUsesGpu(b)                                    ? "cpu"
                                    : b.device == Device::Any && b.algo->cpuAndGpu() ? "cpu+gpu"
                                                                                       : "gpu"},
                         {"hashrate_10s", miner.blockHashrate(b.index, 10) + gpus.blockHashrate(b.index, 10)},
                         {"hashrate_60s", miner.blockHashrate(b.index, 60) + gpus.blockHashrate(b.index, 60)},
                         {"pool",
                          {{"url", s.poolUrl},
                           {"connected", s.connected},
                           {"difficulty", s.difficulty},
                           {"height", s.height},
                           {"latency_ms", s.avgLatencyMs},
                           {"tls_fingerprint", s.tlsFingerprint}}},
                         {"shares", {{"accepted", s.accepted}, {"rejected", s.rejected}, {"stale", s.stale}}}});
    }
    j["algorithms"] = algos;
    json threads = json::array();
    for (const auto& t : miner.threads()) {
        std::string algo = t.block >= 0 ? cfg.blocks[size_t(t.block)].algo->name : "";
        threads.push_back({{"id", t.id},
                           {"cpu", t.cpu},
                           {"group", t.group},
                           {"algorithm", algo},
                           {"hashrate_10s", t.hashrate10s},
                           {"hashrate_60s", t.hashrate60s},
                           {"hashes", t.hashes}});
    }
    const auto& c = platform::cpu();
    j["cpu"] = {{"brand", c.brand}, {"threads", miner.threadCount()}, {"thread_list", threads}};
    json gpuList = json::array();
    for (const auto& g : gpus.devices()) {
        gpuList.push_back({{"id", g.id},
                           {"name", g.name},
                           {"pci_bus_id", g.pciBusId},
                           {"algorithm", g.block >= 0 ? cfg.blocks[size_t(g.block)].algo->name : ""},
                           {"paused", g.paused},
                           {"hashrate_10s", g.hashrate10s},
                           {"hashrate_60s", g.hashrate60s},
                           {"hashes", g.hashes},
                           {"temperature", g.sensors.temperature},
                           {"fan", g.sensors.fanPercent},
                           {"power", g.sensors.powerWatts},
                           {"core_clock", g.sensors.coreClockMhz},
                           {"memory_clock", g.sensors.memClockMhz}});
    }
    j["gpu"] = gpuList;
    return j;
}

void printSummary(const Config& cfg, const std::vector<std::unique_ptr<PoolManager>>& pools, const Miner& miner,
                  const GpuMiner& gpus) {
    for (const auto& pm : pools) {
        const auto& b = pm->block();
        PoolStats s = pm->stats();
        log::notice("stats", b.algo->name + ": " +
                                 formatHashrate(miner.blockHashrate(b.index, 10) + gpus.blockHashrate(b.index, 10)) +
                                 " (10s) " +
                                 formatHashrate(miner.blockHashrate(b.index, 60) + gpus.blockHashrate(b.index, 60)) +
                                 " (60s) | shares " +
                                 std::to_string(s.accepted) + " accepted, " + std::to_string(s.rejected) +
                                 " rejected, " + std::to_string(s.stale) + " stale | " +
                                 (s.connected ? s.poolUrl : std::string("disconnected")));
    }
    if (gpus.active() && !miner.threads().empty())
        log::info("stats", "  CPU " + formatHashrate(miner.totalHashrate(10)) + " (" +
                               std::to_string(miner.threads().size()) + " threads)");
    for (const auto& g : gpus.devices()) {
        std::string line = "  GPU" + std::to_string(g.id) + " " + formatHashrate(g.hashrate10s);
        if (g.sensors.temperature >= 0) line += " | " + std::to_string(g.sensors.temperature) + "C";
        if (g.sensors.powerWatts >= 0) line += " " + std::to_string(g.sensors.powerWatts) + "W";
        if (g.sensors.fanPercent >= 0) line += " fan " + std::to_string(g.sensors.fanPercent) + "%";
        if (g.sensors.powerWatts > 0 && g.hashrate10s > 0)
            line += " | " + formatHashrate(g.hashrate10s / g.sensors.powerWatts) + "/W";
        if (g.paused) line += " | PAUSED (temperature)";
        log::info("stats", line);
    }
    if (log::extended()) {
        for (const auto& t : miner.threads())
            log::info("stats", "  thread " + std::to_string(t.id) + " cpu " + std::to_string(t.cpu) + ": " +
                                   formatHashrate(t.hashrate10s));
    }
}

std::string g_argv0 = "brsminer";

[[noreturn]] void reexec(const Config& cfg) {
    std::vector<char*> argv;
    static std::string self = "/proc/self/exe";
    argv.push_back(const_cast<char*>(g_argv0.c_str()));
    for (const auto& a : cfg.originalArgs) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    setenv("BRS_RESTARTED", "1", 1);  // keeps the log file on restart (mode 0 would truncate it)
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
    if (cfg.version) { std::printf("BRSMiner %s (0%% dev fee)\n", BRS_VERSION); return 0; }
    if (cfg.listAlgorithms) { printAlgorithms(); return 0; }
    if (cfg.listDevices) { gpu::printDevices(cfg.enableIgpu); return 0; }
    if (cfg.selfTest) return runSelfTest() ? 0 : 1;
    if (cfg.setup) return runSetup();
    if (cfg.pearlTuneWorker > 0) return runPearlTuneWorker(cfg);
    if (cfg.pearlTune) return runPearlTune(cfg);
    if (argc == 1) { printUsage(); return 1; }
    if (!validate(cfg, err)) {
        std::fprintf(stderr, "Error: %s\n", err.c_str());
        return 1;
    }

    if (cfg.background) {
        platform::daemonize();
        log::setConsole(false);
    }
    log::setExtended(cfg.extendedLog);
    int logMode = (cfg.logFileMode == 0 && getenv("BRS_RESTARTED")) ? 1 : cfg.logFileMode;
    if (!cfg.logFile.empty() && !log::openFile(cfg.logFile, logMode))
        std::fprintf(stderr, "Warning: cannot open log file %s\n", cfg.logFile.c_str());
    platform::setConsoleTitle(cfg.consoleTitle.empty() ? "BRSMiner" : cfg.consoleTitle);

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGPIPE, SIG_IGN);

    const auto& c = platform::cpu();
    log::notice("brs", std::string("BRSMiner ") + BRS_VERSION + " - developer fee 0.00%");
    log::info("cpu", c.brand + " | " + std::to_string(c.logical) + " threads | L3 " +
                         std::to_string(c.l3Bytes >> 20) + " MB | AES " + (c.aes ? "yes" : "no") + " | AVX2 " +
                         (c.avx2 ? "yes" : "no") + (c.hybrid ? " | hybrid" : "") + " | NUMA nodes " + std::to_string(platform::numaNodeCount()));
    if (cfg.dnsOverHttps >= 0) log::info("net", std::string("DNS-over-HTTPS via ") + dohProviderName(cfg.dnsOverHttps));
    if (!cfg.gpuOptions.empty())
        log::warn("gpu", "GPU/OC options were given but this build mines on CPU only; they are ignored");

    platform::setProcessPriority(cfg.minerPriority);

    if (!cfg.startupScript.empty()) {
        log::info("brs", "Running startup script " + cfg.startupScript);
        int rc = platform::runScript(cfg.startupScript);
        if (rc != 0) log::warn("brs", "Startup script exited with status " + std::to_string(rc));
    }

    bool usesRandomX = false;
    for (const auto& b : cfg.blocks) usesRandomX = usesRandomX || b.algo->impl == Impl::RandomX;
    bool msrApplied = false;
    if (usesRandomX && (!cfg.disableMsrTweaks || cfg.forceMsrTweaks))
        msrApplied = msr::apply(cfg.msrPreset, cfg.msrTweaks, cfg.forceMsrTweaks);
    // Sized for one RandomX VM per logical CPU, the most the CPU miner starts.
    if (usesRandomX && !cfg.disableHugePages) hugepages::reserve(c.logical, cfg.randomx1GbPages);

    std::atomic<uint64_t> jobVersion{0};
    std::vector<std::unique_ptr<PoolManager>> pools;
    std::vector<PoolManager*> poolPtrs;
    for (const auto& b : cfg.blocks) {
        auto pm = std::make_unique<PoolManager>(b, cfg, jobVersion);
        pm->onRestartRequest = requestRestart;
        poolPtrs.push_back(pm.get());
        pools.push_back(std::move(pm));
    }

    Miner miner(cfg, poolPtrs, jobVersion);
    auto undoTweaks = [&] {
        if (msrApplied) msr::restore();
        hugepages::restore();
    };
    if (!miner.start(err)) {
        log::error("brs", err);
        undoTweaks();
        return 1;
    }
    GpuMiner gpus(cfg, poolPtrs, jobVersion);
    if (!gpus.start(err)) {
        log::error("gpu", err);
        miner.stop();
        shutdownHashers();
        undoTweaks();
        return 1;
    }
    for (auto& pm : pools) pm->start();

    const uint64_t startMs = nowMs();
    std::unique_ptr<ApiServer> api;
    if (cfg.apiEnable) {
        ApiServer::Handlers h;
        h.stats = [&] { return buildStats(cfg, pools, miner, gpus, startMs); };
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
        gpus.sample();
        uint64_t now = nowMs();

        if (now - lastSummary >= 30000) {
            lastSummary = now;
            printSummary(cfg, pools, miner, gpus);
        }
        if (!cfg.disableWorkerWatchdog && std::max(miner.maxStallMs(), gpus.maxStallMs()) > 120000) {
            log::error("watchdog", "A worker thread stopped responding");
            requestRestart("worker watchdog");
        }
        if (cfg.maxNoShareSent > 0) {
            uint64_t last = startMs;
            for (const auto& pm : pools) last = std::max(last, pm->stats().lastAcceptedMs);
            if (now - last > uint64_t(cfg.maxNoShareSent) * 1000)
                requestRestart("no accepted share for " + std::to_string(cfg.maxNoShareSent) + " s");
        }
        if (cfg.shutdownTemperature > 0 && !cfg.gpuSensorsDisable && now - lastTempCheck > 10000) {
            lastTempCheck = now;
            int t = gpu::maxTemperature();
            if (t >= cfg.shutdownTemperature) {
                log::error("temp", "GPU temperature " + std::to_string(t) + "C reached --shutdown-temperature, "
                                   "shutting down the system");
                platform::systemShutdown();
                g_stop = true;
            }
        }
    }

    if (g_restart) {
        std::lock_guard<std::mutex> lock(g_reasonMutex);
        log::warn("brs", "Restarting miner: " + g_restartReason);
    } else {
        log::info("brs", "Shutting down");
    }

    if (g_restart && cfg.forcedShutdown) {
        undoTweaks();
        nvml::resetAll();
        reexec(cfg);
    }
    if (api) api->stop();
    for (auto& pm : pools) pm->stop();
    miner.stop();
    gpus.stop();
    shutdownHashers();
    undoTweaks();  // after shutdownHashers() has freed the huge pages
    if (g_restart) reexec(cfg);
    return 0;
}
