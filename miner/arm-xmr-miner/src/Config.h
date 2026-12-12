#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Util.h"

namespace axm {

struct PoolConfig {
    std::string host;
    uint16_t port = 0;
    std::string wallet;
    std::string worker;
    std::string password = "x";
    bool tls = false;
    bool nicehash = false;
    int jobTimeout = 0;         // seconds, 0 = disabled
    bool keepalive = false;
    bool sendStales = false;

    std::string url() const { return host + ":" + std::to_string(port); }
};

// Which cores of a big.LITTLE CPU (e.g. RK3588: 4x Cortex-A76 + 4x Cortex-A55) to mine on.
enum class CoreSet { All, Big, Little };

struct Config {
    std::vector<PoolConfig> pools;  // failover order

    // CPU
    int cpuThreads = 0;            // 0 = auto
    int cpuThreadsPercent = 100;
    int cpuThreadsReduce = 0;
    int cpuIntensity = 1;          // nonce batch multiplier: 1, 2, 4
    int cpuThreadPriority = 2;     // 1..5
    uint64_t cpuAffinity = 0;      // 0 = auto
    CoreSet cores = CoreSet::All;
    bool disableAutoAffinity = false;
    bool disableHugePages = false;
    bool randomx1GbPages = false;
    bool randomxLightMode = false; // 256 MB cache only, no 2 GB dataset (for boards with < 4 GB RAM)
    int randomxInitThreads = 0;    // 0 = all CPUs

    // Thermal (SoC sensors in /sys/class/thermal)
    int pauseTemperature = 0;      // pause mining at this C, resume 5 C lower; 0 = off
    int shutdownTemperature = 0;   // power the board off at this C; 0 = off

    // Generic
    bool apiEnable = false;
    std::string apiHost = "127.0.0.1";
    uint16_t apiPort = 21550;
    std::string apiRigName;
    std::string apiRigRestartUrl, apiRigShutdownUrl, apiMinerRestartUrl;
    bool background = false;
    int benchmarkSeconds = 0;      // > 0: offline benchmark, no pool
    bool disableWorkerWatchdog = false;
    int dnsOverHttps = -1;         // -1 = system resolver
    bool enableRestartOnRejected = false;
    bool extendedLog = false;
    bool forcedShutdown = false;
    int giveUpLimit = 3;
    std::string logFile;
    int logFileMode = 0;
    int mainPoolReconnect = 600;
    int maxNoSubmitResponses = 10;
    int maxNoShareSent = 0;
    int maxRejectedShares = 15;
    int minerPriority = 3;
    std::string proxy;
    int retryTime = 10;
    std::string consoleTitle;
    bool setup = false;
    std::string startupScript;
    bool selfTest = false;
    bool listDevices = false;
    bool help = false;
    bool version = false;

    std::vector<std::string> originalArgs;
};

// Parses argv into `cfg`. On error returns false and fills `error`.
bool parseCommandLine(int argc, char** argv, Config& cfg, std::string& error);
void printUsage();

}  // namespace axm
