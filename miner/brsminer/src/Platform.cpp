#include "Platform.h"

#include <cpuid.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include "Log.h"
#include "Util.h"

namespace brs::platform {

namespace {

std::string readFile(const std::string& path) {
    std::ifstream f(path);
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

CpuInfo detect() {
    CpuInfo c;
    unsigned a, b, cc, d;
    char vendor[13] = {0};
    if (__get_cpuid(0, &a, &b, &cc, &d)) {
        std::memcpy(vendor, &b, 4);
        std::memcpy(vendor + 4, &d, 4);
        std::memcpy(vendor + 8, &cc, 4);
        c.vendor = vendor;
    }
    if (__get_cpuid(1, &a, &b, &cc, &d)) {
        c.aes = cc & bit_AES;
        int base = (a >> 8) & 0xf, ext = (a >> 20) & 0xff;
        c.family = base == 0xf ? base + ext : base;
        c.model = ((a >> 4) & 0xf) | (((a >> 16) & 0xf) << 4);
    }
    if (__get_cpuid_count(7, 0, &a, &b, &cc, &d)) {
        c.avx2 = b & bit_AVX2;
        c.hybrid = d & (1u << 15);
    }
    char brand[49] = {0};
    if (__get_cpuid(0x80000000, &a, &b, &cc, &d) && a >= 0x80000004) {
        for (unsigned i = 0; i < 3; ++i) {
            __get_cpuid(0x80000002 + i, &a, &b, &cc, &d);
            std::memcpy(brand + i * 16, &a, 4);
            std::memcpy(brand + i * 16 + 4, &b, 4);
            std::memcpy(brand + i * 16 + 8, &cc, 4);
            std::memcpy(brand + i * 16 + 12, &d, 4);
        }
    }
    c.brand = trim(brand);

    cpu_set_t set;
    std::vector<int> online;
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        for (int i = 0; i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(i, &set)) online.push_back(i);
    }
    if (online.empty())
        for (long i = 0; i < sysconf(_SC_NPROCESSORS_ONLN); ++i) online.push_back(int(i));
    c.logical = int(online.size());

    // Order: first sibling of every core, then second siblings, etc.
    std::vector<std::pair<int, int>> ranked;  // (sibling rank, cpu)
    std::set<std::string> l3Seen;
    for (int cpuId : online) {
        std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpuId);
        auto sib = parseCpuList(readFile(base + "/topology/thread_siblings_list"));
        int rank = 0;
        for (size_t i = 0; i < sib.size(); ++i)
            if (sib[i] == cpuId) rank = int(i);
        ranked.emplace_back(rank, cpuId);
        for (int idx = 0; idx < 8; ++idx) {
            std::string cdir = base + "/cache/index" + std::to_string(idx);
            if (readFile(cdir + "/level") != "3") continue;
            std::string shared = readFile(cdir + "/shared_cpu_list");
            if (l3Seen.insert(shared).second) c.l3Bytes += parseCacheSize(readFile(cdir + "/size"));
        }
    }
    std::stable_sort(ranked.begin(), ranked.end());
    for (auto& r : ranked) c.preferredOrder.push_back(r.second);
    return c;
}

int niceFor(int level) {
    static const int map[] = {19, 10, 0, -5, -10};
    return map[std::clamp(level, 1, 5) - 1];
}

}  // namespace

const CpuInfo& cpu() {
    static const CpuInfo info = detect();
    return info;
}

int numaNodeCount() {
    int n = 0;
    while (access(("/sys/devices/system/node/node" + std::to_string(n)).c_str(), F_OK) == 0) ++n;
    return n;
}

std::vector<int> numaNodeCpus(int node) {
    return parseCpuList(readFile("/sys/devices/system/node/node" + std::to_string(node) + "/cpulist"));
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

void spawnScript(const std::string& path) {
    // Double fork so the script is reparented to init and never becomes a zombie.
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            execl("/bin/sh", "/bin/sh", path.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, nullptr, 0);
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

}  // namespace brs::platform
