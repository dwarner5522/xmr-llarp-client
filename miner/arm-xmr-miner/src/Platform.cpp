#include "Platform.h"

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "Log.h"
#include "Util.h"

namespace axm::platform {

namespace {

// Tests can point /proc and /sys at a fixture tree (e.g. tests/fixtures/orangepi5) via AXM_SYSROOT.
std::string sysPath(const std::string& path) {
    static const char* root = std::getenv("AXM_SYSROOT");
    return root && *root ? root + path : path;
}

std::string readFile(const std::string& path) {
    std::ifstream f(sysPath(path));
    if (!f) return "";
    std::stringstream ss;
    ss << f.rdbuf();
    return trim(ss.str());
}

// Parses Linux cpulist format: "0-3,8,10-11".
std::vector<int> parseCpuList(const std::string& s) {
    std::vector<int> out;
    for (const auto& part : split(s, ',')) {
        if (part.empty()) continue;
        size_t dash = part.find('-');
        int a = std::atoi(part.c_str());
        int b = dash == std::string::npos ? a : std::atoi(part.c_str() + dash + 1);
        for (int i = a; i <= b; ++i) out.push_back(i);
    }
    return out;
}

size_t parseCacheSize(const std::string& s) {
    size_t n = std::strtoull(s.c_str(), nullptr, 10);
    if (s.find('K') != std::string::npos) n *= 1024;
    else if (s.find('M') != std::string::npos) n *= 1024 * 1024;
    return n;
}

// Arm Ltd. (implementer 0x41) part numbers from the MIDR register.
const char* armPartName(unsigned part) {
    switch (part) {
        case 0xd03: return "Cortex-A53";
        case 0xd04: return "Cortex-A35";
        case 0xd05: return "Cortex-A55";
        case 0xd07: return "Cortex-A57";
        case 0xd08: return "Cortex-A72";
        case 0xd09: return "Cortex-A73";
        case 0xd0a: return "Cortex-A75";
        case 0xd0b: return "Cortex-A76";
        case 0xd0c: return "Neoverse-N1";
        case 0xd0d: return "Cortex-A77";
        case 0xd40: return "Neoverse-V1";
        case 0xd41: return "Cortex-A78";
        case 0xd44: return "Cortex-X1";
        case 0xd46: return "Cortex-A510";
        case 0xd47: return "Cortex-A710";
        case 0xd48: return "Cortex-X2";
        case 0xd49: return "Neoverse-N2";
        case 0xd4d: return "Cortex-A715";
        case 0xd4e: return "Cortex-X3";
        case 0xd4f: return "Neoverse-V2";
        case 0xd80: return "Cortex-A520";
        case 0xd81: return "Cortex-A720";
        case 0xd82: return "Cortex-X4";
        default: return nullptr;
    }
}

// Device-tree strings are NUL-separated and NUL-terminated.
std::string readDtString(const std::string& path, bool firstOnly) {
    std::ifstream f(sysPath(path), std::ios::binary);
    if (!f) return "";
    std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (firstOnly) return trim(std::string(raw.c_str()));
    for (char& ch : raw)
        if (ch == '\0') ch = ' ';
    return trim(raw);
}

// /proc/cpuinfo: per-processor "CPU part" on ARM, "model name" and the feature list everywhere.
void parseProcCpuinfo(std::map<int, std::string>& names, bool& aes, std::string& modelName) {
    std::ifstream f(sysPath("/proc/cpuinfo"));
    std::string line;
    int current = -1;
    unsigned implementer = 0;
    while (std::getline(f, line)) {
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = trim(line.substr(0, colon)), val = trim(line.substr(colon + 1));
        if (key == "processor") current = std::atoi(val.c_str());
        else if (key == "CPU implementer") implementer = unsigned(std::strtoul(val.c_str(), nullptr, 0));
        else if (key == "CPU part" && current >= 0) {
            const char* n = implementer == 0x41 ? armPartName(unsigned(std::strtoul(val.c_str(), nullptr, 0))) : nullptr;
            names[current] = n ? n : "ARM core (part " + val + ")";
        } else if (key == "model name" && modelName.empty()) {
            modelName = val;
        } else if (key == "Features" || key == "flags") {
            for (const auto& feat : split(val, ' '))
                if (feat == "aes") aes = true;
        }
    }
}

CpuInfo detect() {
    CpuInfo c;
    struct utsname u {};
    if (uname(&u) == 0) c.arch = u.machine;
    c.board = readDtString("/proc/device-tree/model", true);
    {
        // "xunlong,orangepi-5 rockchip,rk3588s": the last entry is usually the SoC.
        auto compat = split(readDtString("/proc/device-tree/compatible", false), ' ');
        if (!compat.empty()) c.soc = compat.back();
    }

    std::map<int, std::string> names;
    std::string modelName;
    parseProcCpuinfo(names, c.aes, modelName);

    cpu_set_t set;
    std::vector<int> online;
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        for (int i = 0; i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(i, &set)) online.push_back(i);
    }
    if (online.empty())
        for (long i = 0; i < sysconf(_SC_NPROCESSORS_ONLN); ++i) online.push_back(int(i));
    c.logical = int(online.size());

    std::vector<std::pair<int, int>> siblingRank;  // (rank within SMT siblings, cpu)
    std::set<std::string> l3Seen;
    for (int cpuId : online) {
        std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpuId);
        Core core;
        core.id = cpuId;
        core.name = names.count(cpuId) ? names[cpuId] : modelName;
        core.capacity = std::atoi(readFile(base + "/cpu_capacity").c_str());
        core.maxKhz = uint32_t(std::strtoul(readFile(base + "/cpufreq/cpuinfo_max_freq").c_str(), nullptr, 10));
        for (int idx = 0; idx < 8; ++idx) {
            std::string cdir = base + "/cache/index" + std::to_string(idx);
            std::string level = readFile(cdir + "/level");
            if (level.empty()) break;
            if (level == "2") core.l2Bytes = parseCacheSize(readFile(cdir + "/size"));
            if (level != "3") continue;
            std::string shared = readFile(cdir + "/shared_cpu_list");
            if (l3Seen.insert(shared).second) c.l3Bytes += parseCacheSize(readFile(cdir + "/size"));
        }
        auto sib = parseCpuList(readFile(base + "/topology/thread_siblings_list"));
        int rank = 0;
        for (size_t i = 0; i < sib.size(); ++i)
            if (sib[i] == cpuId) rank = int(i);
        siblingRank.emplace_back(rank, cpuId);
        c.cores.push_back(core);
    }

    // Classify big vs little: by cpu_capacity when the kernel exposes it, else by max frequency.
    int maxCap = 0, minCap = 1 << 30;
    uint32_t maxFreq = 0, minFreq = ~0u;
    for (const auto& k : c.cores) {
        maxCap = std::max(maxCap, k.capacity);
        minCap = std::min(minCap, k.capacity);
        maxFreq = std::max(maxFreq, k.maxKhz);
        minFreq = std::min(minFreq, k.maxKhz);
    }
    bool byCap = maxCap > 0 && minCap != maxCap;
    bool byFreq = !byCap && maxFreq > 0 && minFreq != maxFreq;
    std::set<std::string> distinctNames;
    for (const auto& k : c.cores) distinctNames.insert(k.name);
    for (auto& k : c.cores) {
        if (byCap) k.big = k.capacity * 10 >= maxCap * 8;  // within 80% of the fastest
        else if (byFreq) k.big = uint64_t(k.maxKhz) * 10 >= uint64_t(maxFreq) * 8;
    }
    c.bigLittle = byCap || byFreq;

    // Brand: "4x Cortex-A76 + 4x Cortex-A55", fastest first.
    std::vector<std::pair<std::string, int>> groups;  // keeps first-seen order of the sorted list
    std::vector<Core> sorted = c.cores;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Core& a, const Core& b) {
        if (a.big != b.big) return a.big;
        return a.capacity > b.capacity;
    });
    for (const auto& k : sorted) {
        auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == k.name; });
        if (it == groups.end()) groups.emplace_back(k.name, 1);
        else ++it->second;
    }
    for (const auto& g : groups) {
        if (!c.brand.empty()) c.brand += " + ";
        c.brand += std::to_string(g.second) + "x " + (g.first.empty() ? "CPU" : g.first);
    }

    // Preferred order: first SMT sibling of every core, big cores before little ones.
    std::map<int, const Core*> byId;
    for (const auto& k : c.cores) byId[k.id] = &k;
    std::stable_sort(siblingRank.begin(), siblingRank.end(), [&](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        const Core* ca = byId[a.second];
        const Core* cb = byId[b.second];
        if (ca->big != cb->big) return ca->big;
        if (ca->capacity != cb->capacity) return ca->capacity > cb->capacity;
        return a.second < b.second;
    });
    for (auto& r : siblingRank) c.preferredOrder.push_back(r.second);
    return c;
}

int niceFor(int level) {
    static const int map[] = {19, 10, 0, -5, -10};
    return map[std::clamp(level, 1, 5) - 1];
}

uint64_t meminfoValue(const std::string& text, const char* key) {
    size_t p = text.find(std::string("\n") + key + ":");
    if (p == std::string::npos) {
        if (text.rfind(std::string(key) + ":", 0) != 0) return 0;
        p = 0;
    } else {
        ++p;
    }
    return std::strtoull(text.c_str() + p + std::strlen(key) + 1, nullptr, 10);
}

}  // namespace

const CpuInfo& cpu() {
    static const CpuInfo info = detect();
    return info;
}

std::vector<int> bigCores() {
    std::vector<int> out;
    for (int id : cpu().preferredOrder)
        for (const auto& k : cpu().cores)
            if (k.id == id && k.big) out.push_back(id);
    return out;
}

std::vector<int> littleCores() {
    std::vector<int> out;
    for (int id : cpu().preferredOrder)
        for (const auto& k : cpu().cores)
            if (k.id == id && !k.big) out.push_back(id);
    return out;
}

MemInfo memory() {
    MemInfo m;
    std::string t = readFile("/proc/meminfo");
    m.totalBytes = meminfoValue(t, "MemTotal") * 1024;
    m.availableBytes = meminfoValue(t, "MemAvailable") * 1024;
    m.hugePagesTotal = meminfoValue(t, "HugePages_Total");
    m.hugePagesFree = meminfoValue(t, "HugePages_Free");
    m.hugePageBytes = meminfoValue(t, "Hugepagesize") * 1024;
    std::string thp = readFile("/sys/kernel/mm/transparent_hugepage/enabled");  // "always [madvise] never"
    size_t a = thp.find('['), b = thp.find(']');
    if (a != std::string::npos && b != std::string::npos && b > a) m.thp = thp.substr(a + 1, b - a - 1);
    return m;
}

std::vector<Sensor> sensors() {
    std::vector<Sensor> out;
    DIR* d = opendir(sysPath("/sys/class/thermal").c_str());
    if (!d) return out;
    std::vector<std::string> zones;
    while (dirent* e = readdir(d))
        if (std::strncmp(e->d_name, "thermal_zone", 12) == 0) zones.push_back(e->d_name);
    closedir(d);
    std::sort(zones.begin(), zones.end(), [](const std::string& a, const std::string& b) {
        return std::atoi(a.c_str() + 12) < std::atoi(b.c_str() + 12);
    });
    for (const auto& z : zones) {
        std::string base = "/sys/class/thermal/" + z;
        std::string temp = readFile(base + "/temp");
        if (temp.empty()) continue;
        Sensor s;
        s.name = readFile(base + "/type");
        if (s.name.empty()) s.name = z;
        s.milliC = std::atoi(temp.c_str());
        out.push_back(s);
    }
    return out;
}

int cpuTemperature() {
    // RK3588: soc-thermal, bigcore0/1-thermal, littlecore-thermal; x86: x86_pkg_temp.
    int best = -1, any = -1;
    for (const auto& s : sensors()) {
        int c = s.milliC / 1000;
        if (c <= -40 || c > 200) continue;
        any = std::max(any, c);
        std::string n = toLower(s.name);
        if (n.find("cpu") != std::string::npos || n.find("core") != std::string::npos ||
            n.find("soc") != std::string::npos || n.find("pkg") != std::string::npos)
            best = std::max(best, c);
    }
    return best >= 0 ? best : any;
}

uint32_t currentKhz(int cpuId) {
    std::string v = readFile("/sys/devices/system/cpu/cpu" + std::to_string(cpuId) + "/cpufreq/scaling_cur_freq");
    return uint32_t(std::strtoul(v.c_str(), nullptr, 10));
}

bool setThreadAffinity(int cpuId) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpuId, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

void setThreadPriority(int level) {
    // On Linux nice values are per thread.
    setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), niceFor(level));
}

void setProcessPriority(int level) {
    if (setpriority(PRIO_PROCESS, 0, niceFor(level)) != 0 && niceFor(level) < 0)
        log::warn("system", "Raising process priority requires root; keeping default");
}

void setThreadName(const std::string& name) { pthread_setname_np(pthread_self(), name.substr(0, 15).c_str()); }

bool isRoot() { return geteuid() == 0; }

int runScript(const std::string& path, const std::vector<std::string>& args) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>("/bin/sh"));
        argv.push_back(const_cast<char*>(path.c_str()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execv("/bin/sh", argv.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void daemonize() {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) _exit(0);
    setsid();
    signal(SIGHUP, SIG_IGN);
    pid = fork();
    if (pid > 0) _exit(0);
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > 2) close(fd);
    }
}

void setConsoleTitle(const std::string& title) {
    if (isatty(STDOUT_FILENO)) {
        std::printf("\033]0;%s\007", title.c_str());
        std::fflush(stdout);
    }
}

void systemReboot() {
    sync();
    if (std::system("shutdown -r now") != 0) log::error("system", "Reboot failed (requires root)");
}

void systemShutdown() {
    sync();
    if (std::system("shutdown -h now") != 0) log::error("system", "Shutdown failed (requires root)");
}

}  // namespace axm::platform
