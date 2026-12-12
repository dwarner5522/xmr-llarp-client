#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace brs::gpu {

struct Device {
    int id = 0;
    std::string vendor;    // "nvidia", "amd", "intel", or raw vendor string
    std::string name;
    std::string api;       // "OpenCL" / "NVML"
    uint64_t memory = 0;
    bool integrated = false;
    int temperature = -1;  // C, -1 if unknown
    int fanPercent = -1;
    int powerWatts = -1;
};

// Enumerates GPUs through runtime-loaded vendor libraries (dlopen).
std::vector<Device> enumerate(bool includeIntegrated, bool sensors);
// Hottest GPU temperature in C, or -1 when no sensor is readable.
int maxTemperature();
void printDevices(bool includeIntegrated);

}  // namespace brs::gpu
