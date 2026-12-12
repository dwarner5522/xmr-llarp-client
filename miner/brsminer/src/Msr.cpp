#include "Msr.h"

#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "Log.h"
#include "Platform.h"

namespace brs::msr {

namespace {

struct Reg {
    uint32_t reg;
    uint64_t value;
    uint64_t mask;  // bits of `value` that are written; others keep their current state
};

struct Preset {
    const char* name;
    std::vector<Reg> regs;
};

constexpr uint64_t kAll = ~0ULL;

// Register values commonly used for RandomX prefetcher / cache tuning.
const std::vector<Preset> kAmdPresets = {
    {"Zen1/Zen2", {{0xC0011020, 0x0, kAll}, {0xC0011021, 0x40, ~0x20ULL}, {0xC0011022, 0x1510000, kAll},
                   {0xC001102B, 0x2000CC16, kAll}}},
    {"Zen3", {{0xC0011020, 0x0004480000000000, kAll}, {0xC0011021, 0x001C000200000040, ~0x20ULL},
              {0xC0011022, 0xC000000401570000, kAll}, {0xC001102B, 0x2000CC10, kAll}}},
    {"Zen4", {{0xC0011020, 0x0004400000000000, kAll}, {0xC0011021, 0x0004000000000040, ~0x20ULL},
              {0xC0011022, 0x8680000401570000, kAll}, {0xC001102B, 0x2040CC10, kAll}}},
    {"Zen5", {{0xC0011020, 0x0004400000000000, kAll}, {0xC0011021, 0x0004000000000040, ~0x20ULL},
              {0xC0011022, 0x8680000401570000, kAll}, {0xC001102B, 0x2040CC10, kAll}}},
};

const Preset kIntelPreset = {"Intel", {{0x1A4, 0xF, kAll}}};

struct Saved {
    int cpu;
    uint32_t reg;
    uint64_t value;
};
std::vector<Saved> g_saved;

bool readMsr(int cpu, uint32_t reg, uint64_t& v) {
    int fd = open(("/dev/cpu/" + std::to_string(cpu) + "/msr").c_str(), O_RDONLY);
    if (fd < 0) return false;
    bool ok = pread(fd, &v, sizeof(v), reg) == sizeof(v);
    close(fd);
    return ok;
}

bool writeMsr(int cpu, uint32_t reg, uint64_t v) {
    int fd = open(("/dev/cpu/" + std::to_string(cpu) + "/msr").c_str(), O_WRONLY);
    if (fd < 0) return false;
    bool ok = pwrite(fd, &v, sizeof(v), reg) == sizeof(v);
    close(fd);
    return ok;
}

int autoAmdPreset(int family, int model) {
    if (family == 0x17) return 0;
    if (family == 0x19) return (model >= 0x60 || (model >= 0x10 && model < 0x20)) ? 2 : 1;
    if (family >= 0x1A) return 3;
    return -1;
}

}  // namespace

bool apply(int preset, int tweaks, bool force) {
    const auto& c = platform::cpu();
    if (!platform::isRoot()) {
        log::warn("msr", "MSR tweaks need root privileges; skipping (use --disable-msr-tweaks to silence)");
        return false;
    }
    if (access("/dev/cpu/0/msr", F_OK) != 0 && std::system("modprobe msr allow_writes=on > /dev/null 2>&1") != 0) {
        log::warn("msr", "msr kernel module unavailable; skipping MSR tweaks");
        return false;
    }

    Preset chosen;
    if (c.vendor == "AuthenticAMD") {
        int p = preset >= 0 ? preset : autoAmdPreset(c.family, c.model);
        if (p < 0 && !force) {
            log::warn("msr", "No MSR preset for this AMD CPU family; use --force-msr-tweaks with --msr-use-preset");
            return false;
        }
        chosen = kAmdPresets[size_t(p < 0 ? 0 : p)];
        if (tweaks > 0) {  // tweak sets 1..4 apply a single register of the preset
            if (size_t(tweaks) > chosen.regs.size()) return false;
            Reg only = chosen.regs[size_t(tweaks) - 1];
            chosen.regs.assign(1, only);
        }
    } else if (c.vendor == "GenuineIntel") {
        if (tweaks > 0) {
            log::warn("msr", "Intel CPUs only support tweak set 0");
            return false;
        }
        chosen = kIntelPreset;
    } else {
        log::warn("msr", "Unknown CPU vendor '" + c.vendor + "'; MSR tweaks skipped");
        return false;
    }

    int applied = 0;
    for (int cpuId : c.preferredOrder) {
        for (const auto& r : chosen.regs) {
            uint64_t cur;
            if (!readMsr(cpuId, r.reg, cur)) continue;
            g_saved.push_back({cpuId, r.reg, cur});
            uint64_t v = (cur & ~r.mask) | (r.value & r.mask);
            if (writeMsr(cpuId, r.reg, v)) ++applied;
        }
    }
    if (applied == 0) {
        log::warn("msr", "Failed to write MSRs (is Secure Boot / lockdown enabled?)");
        return false;
    }
    log::notice("msr", std::string("Applied MSR preset '") + chosen.name + "' (" + std::to_string(applied) +
                           " register writes)");
    return true;
}

void restore() {
    for (const auto& s : g_saved) writeMsr(s.cpu, s.reg, s.value);
    if (!g_saved.empty()) log::info("msr", "Restored original MSR values");
    g_saved.clear();
}

}  // namespace brs::msr
