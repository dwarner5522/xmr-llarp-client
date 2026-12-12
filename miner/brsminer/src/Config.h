#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Algorithms.h"

namespace brs {

struct PoolConfig {
    std::string host;
    uint16_t port = 0;
    std::string wallet;
    std::string worker;
    std::string password = "x";
    bool tls = false;
    int esm = -1;               // -1 = auto
    bool nicehash = false;
    int jobTimeout = 0;         // seconds, 0 = disabled
    bool keepalive = false;
    bool sendStales = false;
    double diffFactor = 0;      // 0 = algorithm default

    std::string url() const { return host + ":" + std::to_string(port); }
};

enum class Device { Any, Cpu, Gpu };

struct AlgoBlock {
    const AlgoInfo* algo = nullptr;
    Device device = Device::Any;
    std::vector<PoolConfig> pools;

    // CPU tuning (per algorithm, sep ';')
    int cpuThreads = 0;            // 0 = auto
    int cpuThreadsPercent = 100;
    int cpuIntensity = 1;          // hashes per worker iteration: 1, 2, 4
    int cpuThreadPriority = 2;     // 1..5
    int cpuThreadsReduce = 0;
    uint64_t cpuAffinity = 0;      // 0 = auto
    int cpuNumaNode = -1;
    double busyWaitRecheck = 0;

    // Raw per-pool values collected during parsing, expanded in finalize().
    std::map<std::string, std::string> rawPool;

    int index = 0;
};

struct Config {
    std::vector<AlgoBlock> blocks;
    bool algoStyleCombined = false;  // --algorithm used
    bool algoStyleSplit = false;     // --algorithm-cpu / --algorithm-gpu used

    // Generic
    bool apiEnable = false;
    std::string apiHost = "127.0.0.1";
    uint16_t apiPort = 21550;
    std::string apiRigName;
    std::string apiRigRestartUrl, apiRigShutdownUrl, apiMinerRestartUrl;
    bool background = false;
    bool disableCpu = false;
    bool disableGpu = false;
    std::vector<std::string> disabledGpuVendors;
    bool enableIgpu = false;
    bool disableExtranonceSubscribe = false;
    bool disableWorkerWatchdog = false;
    int dnsOverHttps = -1;  // -1 = system resolver
    bool enableRestartOnRejected = false;
    bool extendedLog = false;
    bool forcedShutdown = false;
    int giveUpLimit = 3;
    int gpuErrorsAlert = 0;
    bool gpuSensorsDisable = false;
    bool listAlgorithms = false;
    bool listDevices = false;
    std::string logFile;
    int logFileMode = 0;
    int mainPoolReconnect = 600;
    int maxNoSubmitResponses = 10;
    int maxNoShareSent = 0;
    int maxRejectedShares = 15;
    int minerPriority = 3;
    std::string proxy;
    bool randomx1GbPages = false;
    std::string rebootScriptGpuWatchdog;
    int retryTime = 10;
    bool setComputeMode = false;
    std::string consoleTitle;
    bool setup = false;
    std::string startupScript;
    int shutdownTemperature = 0;
    std::string verthashDatPath;
    bool selfTest = false;
    bool pearlTune = false;    // --pearl-tune: core clock offset sweep
    int pearlTuneStep = 25;    // MHz between steps
    int pearlTuneMax = 400;    // highest offset tried, MHz
    int pearlTuneTime = 90;    // seconds per step
    int pearlTuneMemStep = 500;   // memory offset MHz between steps, 0 = leave memory alone
    int pearlTuneMemMin = -2000;  // lowest memory offset tried, MHz
    int pearlTuneWorker = 0;   // > 0: run one step for this many seconds (internal)
    bool help = false;
    bool version = false;

    // CPU (global)
    bool disableAutoAffinity = false;
    bool disableHugePages = false;
    bool randomxLightMode = false;  // xmr-llarp-client: 256 MB cache only, no 2 GB dataset
    bool disableMsrTweaks = false;
    bool forceMsrTweaks = false;
    int msrPreset = -1;
    int msrTweaks = -1;
    bool disableNumaBinding = false;

    // GPU and OC options are accepted and kept verbatim; see Gpu.cpp.
    std::map<std::string, std::string> gpuOptions;

    std::vector<std::string> originalArgs;
};

// Parses argv into `cfg`. On error returns false and fills `error`.
bool parseCommandLine(int argc, char** argv, Config& cfg, std::string& error);
void printUsage();

}  // namespace brs
