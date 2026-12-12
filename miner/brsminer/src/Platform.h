#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace brs::platform {

struct CpuInfo {
    std::string brand;
    std::string vendor;          // "GenuineIntel", "AuthenticAMD", ...
    int family = 0, model = 0;
    int logical = 1;
    size_t l3Bytes = 0;          // sum of all distinct L3 caches
    bool aes = false, avx2 = false;
    bool hybrid = false;         // Intel P-core / E-core design (CPUID.7.0:EDX[15])
    // Logical CPUs ordered so one hardware thread per physical core comes first.
    std::vector<int> preferredOrder;
};

const CpuInfo& cpu();
std::vector<int> numaNodeCpus(int node);
int numaNodeCount();

bool setThreadAffinity(int cpu);
void setThreadPriority(int level);   // 1 (lowest) .. 5 (highest)
void setProcessPriority(int level);  // 1 .. 5
void setThreadName(const std::string& name);

bool isRoot();
// Runs a script/command via /bin/sh and waits for it; returns exit status.
int runScript(const std::string& path, const std::vector<std::string>& args = {});
// Starts a script without waiting.
void spawnScript(const std::string& path);
void daemonize();
void setConsoleTitle(const std::string& title);
void systemReboot();
void systemShutdown();

}  // namespace brs::platform
