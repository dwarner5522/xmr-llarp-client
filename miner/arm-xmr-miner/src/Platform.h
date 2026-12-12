#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace axm::platform {

struct Core {
    int id = 0;                  // logical CPU number
    std::string name;            // "Cortex-A76", ...
    int capacity = 0;            // /sys/.../cpu_capacity (1024 = fastest), 0 if unknown
    uint32_t maxKhz = 0;         // cpufreq cpuinfo_max_freq
    size_t l2Bytes = 0;
    bool big = true;             // fastest class of core on this CPU
};

struct CpuInfo {
    std::string board;           // device-tree model, e.g. "Orange Pi 5"
    std::string soc;             // e.g. "rockchip,rk3588s"
    std::string brand;           // summary, e.g. "4x Cortex-A76 + 4x Cortex-A55"
    std::string arch;            // uname machine, e.g. "aarch64"
    int logical = 1;
    size_t l3Bytes = 0;          // sum of all distinct L3 caches
    bool aes = false;            // ARMv8 Crypto Extensions (or AES-NI on x86)
    bool bigLittle = false;      // cores of different capacity
    std::vector<Core> cores;     // online CPUs
    // Logical CPUs, fastest cores first (and one hardware thread per physical core first on SMT CPUs).
    std::vector<int> preferredOrder;
};

const CpuInfo& cpu();
std::vector<int> bigCores();
std::vector<int> littleCores();

struct MemInfo {
    uint64_t totalBytes = 0, availableBytes = 0;
    uint64_t hugePagesTotal = 0, hugePagesFree = 0, hugePageBytes = 0;
    std::string thp;             // transparent hugepage mode: "always", "madvise", "never", "" = unknown
};
MemInfo memory();

struct Sensor {
    std::string name;            // thermal zone type, e.g. "bigcore0-thermal"
    int milliC = 0;
};
std::vector<Sensor> sensors();
// Hottest CPU/SoC sensor in C, or -1 when none is readable.
int cpuTemperature();
// Current frequency of the given CPU in kHz, 0 if unknown.
uint32_t currentKhz(int cpu);

bool setThreadAffinity(int cpu);
void setThreadPriority(int level);   // 1 (lowest) .. 5 (highest)
void setProcessPriority(int level);  // 1 .. 5
void setThreadName(const std::string& name);

bool isRoot();
// Runs a script/command via /bin/sh and waits for it; returns exit status.
int runScript(const std::string& path, const std::vector<std::string>& args = {});
void daemonize();
void setConsoleTitle(const std::string& title);
void systemReboot();
void systemShutdown();

}  // namespace axm::platform
