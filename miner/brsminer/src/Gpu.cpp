#include "Gpu.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>

#include "Util.h"
#include "gpu/CudaBackend.h"
#include "gpu/Nvml.h"

namespace brs::gpu {

namespace {

// --- Minimal OpenCL declarations (avoids a build-time dependency) ----------
using cl_int = int32_t;
using cl_uint = uint32_t;
using cl_ulong = uint64_t;
using cl_bool = uint32_t;
using cl_platform_id = void*;
using cl_device_id = void*;
constexpr cl_ulong CL_DEVICE_TYPE_GPU = 1 << 2;
constexpr cl_uint CL_DEVICE_NAME = 0x102B;
constexpr cl_uint CL_DEVICE_VENDOR = 0x102C;
constexpr cl_uint CL_DEVICE_GLOBAL_MEM_SIZE = 0x101F;
constexpr cl_uint CL_DEVICE_HOST_UNIFIED_MEMORY = 0x1035;

using clGetPlatformIDs_t = cl_int (*)(cl_uint, cl_platform_id*, cl_uint*);
using clGetDeviceIDs_t = cl_int (*)(cl_platform_id, cl_ulong, cl_uint, cl_device_id*, cl_uint*);
using clGetDeviceInfo_t = cl_int (*)(cl_device_id, cl_uint, size_t, void*, size_t*);

// --- Minimal NVML declarations ----------------------------------------------
using nvmlDevice_t = void*;
using nvmlInit_t = int (*)();
using nvmlShutdown_t = int (*)();
using nvmlDeviceGetCount_t = int (*)(unsigned*);
using nvmlDeviceGetHandleByIndex_t = int (*)(unsigned, nvmlDevice_t*);
using nvmlDeviceGetName_t = int (*)(nvmlDevice_t, char*, unsigned);
using nvmlDeviceGetTemperature_t = int (*)(nvmlDevice_t, int, unsigned*);
using nvmlDeviceGetFanSpeed_t = int (*)(nvmlDevice_t, unsigned*);
using nvmlDeviceGetPowerUsage_t = int (*)(nvmlDevice_t, unsigned*);

void* openLib(std::initializer_list<const char*> names) {
    for (const char* n : names)
        if (void* h = dlopen(n, RTLD_NOW | RTLD_LOCAL)) return h;
    return nullptr;
}

std::string normalizeVendor(const std::string& v) {
    std::string l = toLower(v);
    if (l.find("nvidia") != std::string::npos) return "nvidia";
    if (l.find("advanced micro") != std::string::npos || l.find("amd") != std::string::npos) return "amd";
    if (l.find("intel") != std::string::npos) return "intel";
    return v;
}

void enumerateOpenCl(std::vector<Device>& out, bool includeIntegrated) {
    void* lib = openLib({"libOpenCL.so.1", "libOpenCL.so"});
    if (!lib) return;
    auto getPlatforms = reinterpret_cast<clGetPlatformIDs_t>(dlsym(lib, "clGetPlatformIDs"));
    auto getDevices = reinterpret_cast<clGetDeviceIDs_t>(dlsym(lib, "clGetDeviceIDs"));
    auto getInfo = reinterpret_cast<clGetDeviceInfo_t>(dlsym(lib, "clGetDeviceInfo"));
    if (!getPlatforms || !getDevices || !getInfo) return;

    cl_uint np = 0;
    if (getPlatforms(0, nullptr, &np) != 0 || np == 0) return;
    std::vector<cl_platform_id> platforms(np);
    getPlatforms(np, platforms.data(), nullptr);
    for (auto p : platforms) {
        cl_uint nd = 0;
        if (getDevices(p, CL_DEVICE_TYPE_GPU, 0, nullptr, &nd) != 0 || nd == 0) continue;
        std::vector<cl_device_id> devs(nd);
        getDevices(p, CL_DEVICE_TYPE_GPU, nd, devs.data(), nullptr);
        for (auto d : devs) {
            char name[256] = {0}, vendor[256] = {0};
            cl_ulong mem = 0;
            cl_bool unified = 0;
            getInfo(d, CL_DEVICE_NAME, sizeof(name) - 1, name, nullptr);
            getInfo(d, CL_DEVICE_VENDOR, sizeof(vendor) - 1, vendor, nullptr);
            getInfo(d, CL_DEVICE_GLOBAL_MEM_SIZE, sizeof(mem), &mem, nullptr);
            getInfo(d, CL_DEVICE_HOST_UNIFIED_MEMORY, sizeof(unified), &unified, nullptr);
            if (unified && !includeIntegrated) continue;
            Device dev;
            dev.vendor = normalizeVendor(vendor);
            dev.name = trim(name);
            dev.api = "OpenCL";
            dev.memory = mem;
            dev.integrated = unified != 0;
            out.push_back(dev);
        }
    }
}

// Fills sensor readings for NVIDIA GPUs (matched by order) and adds any
// NVIDIA GPU that OpenCL did not report.
void applyNvml(std::vector<Device>& out) {
    void* lib = openLib({"libnvidia-ml.so.1", "libnvidia-ml.so"});
    if (!lib) return;
    auto init = reinterpret_cast<nvmlInit_t>(dlsym(lib, "nvmlInit_v2"));
    auto shutdown = reinterpret_cast<nvmlShutdown_t>(dlsym(lib, "nvmlShutdown"));
    auto count = reinterpret_cast<nvmlDeviceGetCount_t>(dlsym(lib, "nvmlDeviceGetCount_v2"));
    auto handle = reinterpret_cast<nvmlDeviceGetHandleByIndex_t>(dlsym(lib, "nvmlDeviceGetHandleByIndex_v2"));
    auto getName = reinterpret_cast<nvmlDeviceGetName_t>(dlsym(lib, "nvmlDeviceGetName"));
    auto getTemp = reinterpret_cast<nvmlDeviceGetTemperature_t>(dlsym(lib, "nvmlDeviceGetTemperature"));
    auto getFan = reinterpret_cast<nvmlDeviceGetFanSpeed_t>(dlsym(lib, "nvmlDeviceGetFanSpeed"));
    auto getPower = reinterpret_cast<nvmlDeviceGetPowerUsage_t>(dlsym(lib, "nvmlDeviceGetPowerUsage"));
    if (!init || !count || !handle || init() != 0) return;

    unsigned n = 0;
    count(&n);
    std::vector<Device*> nv;
    for (auto& d : out)
        if (d.vendor == "nvidia") nv.push_back(&d);
    for (unsigned i = 0; i < n; ++i) {
        nvmlDevice_t h;
        if (handle(i, &h) != 0) continue;
        Device* d;
        if (i < nv.size()) {
            d = nv[i];
        } else {
            out.push_back(Device{});
            d = &out.back();
            d->vendor = "nvidia";
            d->api = "NVML";
            char name[96] = {0};
            if (getName) getName(h, name, sizeof(name));
            d->name = name;
        }
        unsigned v;
        if (getTemp && getTemp(h, 0, &v) == 0) d->temperature = int(v);
        if (getFan && getFan(h, &v) == 0) d->fanPercent = int(v);
        if (getPower && getPower(h, &v) == 0) d->powerWatts = int(v / 1000);
    }
    if (shutdown) shutdown();
}

}  // namespace

std::vector<Device> enumerate(bool includeIntegrated, bool sensors) {
    std::vector<Device> out;
    enumerateOpenCl(out, includeIntegrated);
    if (sensors) applyNvml(out);
    for (size_t i = 0; i < out.size(); ++i) out[i].id = int(i);
    return out;
}

int maxTemperature() {
    int t = -1;
    for (const auto& d : enumerate(true, true)) t = std::max(t, d.temperature);
    return t;
}

void printDevices(bool includeIntegrated) {
    std::string err;
    auto cudaDevs = cuda::devices(err);
    if (!cudaDevs.empty()) {
        std::printf("CUDA devices (use these ids with --gpu-id):\n");
        std::printf("%-4s %-40s %-14s %10s %6s %8s\n", "ID", "NAME", "PCI BUS", "MEMORY", "TEMP", "POWER");
        for (const auto& d : cudaDevs) {
            nvml::Sensors s;
            nvml::readSensors(d.pciBusId, s);
            char mem[32];
            std::snprintf(mem, sizeof(mem), "%.1f GB", double(d.memory) / (1 << 30));
            std::string temp = s.temperature >= 0 ? std::to_string(s.temperature) + "C" : "-";
            std::string power = s.powerWatts >= 0 ? std::to_string(s.powerWatts) + "W" : "-";
            std::printf("%-4d %-40s %-14s %10s %6s %8s  sm_%d%d\n", d.ordinal, d.name.substr(0, 40).c_str(),
                        d.pciBusId.c_str(), mem, temp.c_str(), power.c_str(), d.major, d.minor);
        }
    } else if (cuda::compiledIn()) {
        std::printf("No CUDA devices: %s\n", err.c_str());
    }

    // Other GPUs (OpenCL) are listed for information; they are not mined yet.
    auto devs = enumerate(includeIntegrated, false);
    bool header = false;
    for (const auto& d : devs) {
        if (!cudaDevs.empty() && d.vendor == "nvidia") continue;
        if (!header) {
            std::printf("\nOther GPUs (OpenCL, monitoring only in this build):\n");
            header = true;
        }
        char mem[32] = "-";
        if (d.memory) std::snprintf(mem, sizeof(mem), "%.1f GB", double(d.memory) / (1 << 30));
        std::printf("  %-8s %-40s %10s%s\n", d.vendor.c_str(), d.name.substr(0, 40).c_str(), mem,
                    d.integrated ? "  (integrated)" : "");
    }
    if (cudaDevs.empty() && !header) std::printf("No GPU devices found.\n");
}

}  // namespace brs::gpu
