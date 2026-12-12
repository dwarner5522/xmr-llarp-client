#include "gpu/Nvml.h"

#include <dlfcn.h>

#include <map>
#include <mutex>
#include <set>

#include "Log.h"
#include "Util.h"

namespace brs::nvml {

namespace {

using Dev = void*;
using Ret = int;  // nvmlReturn_t, 0 == success
constexpr unsigned kTempGpu = 0, kClockGraphics = 0, kClockMem = 2;

struct Api {
    void* lib = nullptr;
    bool ok = false;
    Ret (*init)() = nullptr;
    const char* (*errorString)(Ret) = nullptr;
    Ret (*byPci)(const char*, Dev*) = nullptr;
    Ret (*temperature)(Dev, unsigned, unsigned*) = nullptr;
    Ret (*fanSpeed)(Dev, unsigned*) = nullptr;
    Ret (*powerUsage)(Dev, unsigned*) = nullptr;
    Ret (*clockInfo)(Dev, unsigned, unsigned*) = nullptr;
    Ret (*powerLimit)(Dev, unsigned*) = nullptr;
    Ret (*setPowerLimit)(Dev, unsigned) = nullptr;
    Ret (*setLockedClocks)(Dev, unsigned, unsigned) = nullptr;
    Ret (*resetLockedClocks)(Dev) = nullptr;
    Ret (*setMemLockedClocks)(Dev, unsigned, unsigned) = nullptr;
    Ret (*resetMemLockedClocks)(Dev) = nullptr;
    Ret (*setGpcOffset)(Dev, int) = nullptr;
    Ret (*setMemOffset)(Dev, int) = nullptr;
    Ret (*getGpcOffset)(Dev, int*) = nullptr;
    Ret (*getMemOffset)(Dev, int*) = nullptr;
    Ret (*gpcOffsetRange)(Dev, int*, int*) = nullptr;
    Ret (*memOffsetRange)(Dev, int*, int*) = nullptr;
    Ret (*numFans)(Dev, unsigned*) = nullptr;
    Ret (*setFan)(Dev, unsigned, unsigned) = nullptr;
    Ret (*defaultFan)(Dev, unsigned) = nullptr;
};

std::mutex g_mutex;
Api g_api;
bool g_loaded = false;

// What to undo on reset, per PCI bus id.
std::map<std::string, unsigned> g_origPowerMw;
std::map<std::string, int> g_origCoreOffset, g_origMemOffset;
std::set<std::string> g_lockedCore, g_lockedMem, g_fan;

template <typename F>
void sym(F& f, const char* name) {
    f = reinterpret_cast<F>(dlsym(g_api.lib, name));
}

Api& api() {
    if (g_loaded) return g_api;
    g_loaded = true;
    g_api.lib = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!g_api.lib) g_api.lib = dlopen("libnvidia-ml.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_api.lib) return g_api;
    sym(g_api.init, "nvmlInit_v2");
    sym(g_api.errorString, "nvmlErrorString");
    sym(g_api.byPci, "nvmlDeviceGetHandleByPciBusId_v2");
    sym(g_api.temperature, "nvmlDeviceGetTemperature");
    sym(g_api.fanSpeed, "nvmlDeviceGetFanSpeed");
    sym(g_api.powerUsage, "nvmlDeviceGetPowerUsage");
    sym(g_api.clockInfo, "nvmlDeviceGetClockInfo");
    sym(g_api.powerLimit, "nvmlDeviceGetPowerManagementLimit");
    sym(g_api.setPowerLimit, "nvmlDeviceSetPowerManagementLimit");
    sym(g_api.setLockedClocks, "nvmlDeviceSetGpuLockedClocks");
    sym(g_api.resetLockedClocks, "nvmlDeviceResetGpuLockedClocks");
    sym(g_api.setMemLockedClocks, "nvmlDeviceSetMemoryLockedClocks");
    sym(g_api.resetMemLockedClocks, "nvmlDeviceResetMemoryLockedClocks");
    sym(g_api.setGpcOffset, "nvmlDeviceSetGpcClkVfOffset");
    sym(g_api.setMemOffset, "nvmlDeviceSetMemClkVfOffset");
    sym(g_api.getGpcOffset, "nvmlDeviceGetGpcClkVfOffset");
    sym(g_api.getMemOffset, "nvmlDeviceGetMemClkVfOffset");
    sym(g_api.gpcOffsetRange, "nvmlDeviceGetGpcClkMinMaxVfOffset");
    sym(g_api.memOffsetRange, "nvmlDeviceGetMemClkMinMaxVfOffset");
    sym(g_api.numFans, "nvmlDeviceGetNumFans");
    sym(g_api.setFan, "nvmlDeviceSetFanSpeed_v2");
    sym(g_api.defaultFan, "nvmlDeviceSetDefaultFanSpeed_v2");
    g_api.ok = g_api.init && g_api.byPci && g_api.init() == 0;
    return g_api;
}

bool handle(const std::string& bus, Dev& d) {
    Api& a = api();
    return a.ok && a.byPci(bus.c_str(), &d) == 0;
}

bool result(Ret rc, const char* what, std::string& err) {
    if (rc == 0) return true;
    err = std::string(what) + ": " + (g_api.errorString ? g_api.errorString(rc) : std::to_string(rc));
    if (rc == 4) err += " (run as root)";  // NVML_ERROR_NO_PERMISSION
    return false;
}

bool missing(const char* what, std::string& err) {
    err = std::string(what) + " is not supported by this NVIDIA driver";
    return false;
}

}  // namespace

bool available() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return api().ok;
}

bool readSensors(const std::string& bus, Sensors& out) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return false;
    unsigned v;
    if (g_api.temperature && g_api.temperature(d, kTempGpu, &v) == 0) out.temperature = int(v);
    if (g_api.fanSpeed && g_api.fanSpeed(d, &v) == 0) out.fanPercent = int(v);
    if (g_api.powerUsage && g_api.powerUsage(d, &v) == 0) out.powerWatts = int(v / 1000);
    if (g_api.clockInfo && g_api.clockInfo(d, kClockGraphics, &v) == 0) out.coreClockMhz = int(v);
    if (g_api.clockInfo && g_api.clockInfo(d, kClockMem, &v) == 0) out.memClockMhz = int(v);
    return true;
}

bool setPowerLimit(const std::string& bus, int watts, std::string& err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return missing("NVML", err);
    if (!g_api.setPowerLimit) return missing("power limit control", err);
    unsigned cur = 0;
    if (!g_origPowerMw.count(bus) && g_api.powerLimit && g_api.powerLimit(d, &cur) == 0) g_origPowerMw[bus] = cur;
    return result(g_api.setPowerLimit(d, unsigned(watts) * 1000), "set power limit", err);
}

bool setLockedCoreClock(const std::string& bus, int mhz, std::string& err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return missing("NVML", err);
    if (!g_api.setLockedClocks) return missing("core clock locking", err);
    g_lockedCore.insert(bus);
    return result(g_api.setLockedClocks(d, unsigned(mhz), unsigned(mhz)), "lock core clock", err);
}

bool setLockedMemClock(const std::string& bus, int mhz, std::string& err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return missing("NVML", err);
    if (!g_api.setMemLockedClocks) return missing("memory clock locking", err);
    g_lockedMem.insert(bus);
    return result(g_api.setMemLockedClocks(d, unsigned(mhz), unsigned(mhz)), "lock memory clock", err);
}

bool setCoreOffset(const std::string& bus, int mhz, std::string& err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return missing("NVML", err);
    if (!g_api.setGpcOffset) return missing("core clock offset", err);
    int cur = 0;
    const bool first = !g_origCoreOffset.count(bus);
    if (first) g_origCoreOffset[bus] = g_api.getGpcOffset && g_api.getGpcOffset(d, &cur) == 0 ? cur : 0;
    if (result(g_api.setGpcOffset(d, mhz), "set core clock offset", err)) return true;
    if (first) g_origCoreOffset.erase(bus);  // nothing changed, nothing to restore
    return false;
}

bool setMemOffset(const std::string& bus, int mhz, std::string& err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return missing("NVML", err);
    if (!g_api.setMemOffset) return missing("memory clock offset", err);
    int cur = 0;
    const bool first = !g_origMemOffset.count(bus);
    if (first) g_origMemOffset[bus] = g_api.getMemOffset && g_api.getMemOffset(d, &cur) == 0 ? cur : 0;
    if (result(g_api.setMemOffset(d, mhz), "set memory clock offset", err)) return true;
    if (first) g_origMemOffset.erase(bus);  // nothing changed, nothing to restore
    return false;
}

bool setFanSpeed(const std::string& bus, int percent, std::string& err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return missing("NVML", err);
    if (!g_api.setFan || !g_api.numFans) return missing("fan control", err);
    unsigned fans = 0;
    if (!result(g_api.numFans(d, &fans), "query fans", err)) return false;
    g_fan.insert(bus);
    for (unsigned f = 0; f < fans; ++f)
        if (!result(g_api.setFan(d, f, unsigned(percent)), "set fan speed", err)) return false;
    return true;
}

bool getCoreOffset(const std::string& bus, int& mhz) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    return handle(bus, d) && g_api.getGpcOffset && g_api.getGpcOffset(d, &mhz) == 0;
}

bool getCoreOffsetRange(const std::string& bus, int& minMhz, int& maxMhz) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    return handle(bus, d) && g_api.gpcOffsetRange && g_api.gpcOffsetRange(d, &minMhz, &maxMhz) == 0;
}

bool getMemOffset(const std::string& bus, int& mhz) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    return handle(bus, d) && g_api.getMemOffset && g_api.getMemOffset(d, &mhz) == 0;
}

bool getMemOffsetRange(const std::string& bus, int& minMhz, int& maxMhz) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    return handle(bus, d) && g_api.memOffsetRange && g_api.memOffsetRange(d, &minMhz, &maxMhz) == 0;
}

void resetDevice(const std::string& bus) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Dev d;
    if (!handle(bus, d)) return;
    if (g_api.resetLockedClocks) g_api.resetLockedClocks(d);
    if (g_api.resetMemLockedClocks) g_api.resetMemLockedClocks(d);
    if (g_api.setGpcOffset) g_api.setGpcOffset(d, 0);
    if (g_api.setMemOffset) g_api.setMemOffset(d, 0);
    unsigned fans = 0;
    if (g_api.numFans && g_api.defaultFan && g_api.numFans(d, &fans) == 0)
        for (unsigned f = 0; f < fans; ++f) g_api.defaultFan(d, f);
}

void resetAll() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!api().ok) return;
    Dev d;
    for (const auto& [bus, mw] : g_origPowerMw)
        if (handle(bus, d) && g_api.setPowerLimit) g_api.setPowerLimit(d, mw);
    for (const auto& bus : g_lockedCore)
        if (handle(bus, d) && g_api.resetLockedClocks) g_api.resetLockedClocks(d);
    for (const auto& bus : g_lockedMem)
        if (handle(bus, d) && g_api.resetMemLockedClocks) g_api.resetMemLockedClocks(d);
    for (const auto& [bus, mhz] : g_origCoreOffset)
        if (handle(bus, d) && g_api.setGpcOffset) g_api.setGpcOffset(d, mhz);
    for (const auto& [bus, mhz] : g_origMemOffset)
        if (handle(bus, d) && g_api.setMemOffset) g_api.setMemOffset(d, mhz);
    for (const auto& bus : g_fan) {
        unsigned fans = 0;
        if (handle(bus, d) && g_api.numFans && g_api.defaultFan && g_api.numFans(d, &fans) == 0)
            for (unsigned f = 0; f < fans; ++f) g_api.defaultFan(d, f);
    }
    bool any = !g_origPowerMw.empty() || !g_lockedCore.empty() || !g_lockedMem.empty() || !g_origCoreOffset.empty() ||
               !g_origMemOffset.empty() || !g_fan.empty();
    if (any) log::info("gpu", "Restored the original GPU clocks, power limit and fan control");
    g_origPowerMw.clear();
    g_lockedCore.clear();
    g_lockedMem.clear();
    g_origCoreOffset.clear();
    g_origMemOffset.clear();
    g_fan.clear();
}

}  // namespace brs::nvml
