#include "PearlTune.h"

#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "Algorithms.h"
#include "Job.h"
#include "Log.h"
#include "Platform.h"
#include "Util.h"
#include "gpu/CudaBackend.h"
#include "gpu/Nvml.h"
#include "pearl/PearlEngine.h"

namespace brs {

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

// Lines the worker prints for the supervisor.
constexpr const char* kMeasuring = "TUNE-MEASURING";
constexpr const char* kResult = "TUNE-RESULT";

constexpr int kDefaultTempLimit = 87;    // C; a step stops when the GPU reaches it
constexpr int kWarmupSeconds = 180;      // before the first measured step, so all steps run equally warm
constexpr double kPlateauTolerance = 0.997;  // within 0.3% of the best rate counts as "as fast"

std::vector<std::string> gpuOption(const Config& cfg, const char* key) {
    auto it = cfg.gpuOptions.find(key);
    return it == cfg.gpuOptions.end() ? std::vector<std::string>{} : split(it->second, ',');
}

std::string format(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), f, v);
    return buf;
}

std::string signedMhz(int mhz) { return (mhz >= 0 ? "+" : "") + std::to_string(mhz) + " MHz"; }

struct Clocks {
    int core = 0, mem = 0;  // offsets, MHz
    bool operator==(const Clocks& o) const { return core == o.core && mem == o.mem; }
};

std::string describe(const Clocks& c) { return "core " + signedMhz(c.core) + ", memory " + signedMhz(c.mem); }

struct Step {
    Clocks clocks;
    bool stable = false;
    bool hot = false;       // stopped by the temperature limit, not by an error
    bool external = false;  // another program changed the clocks during the step
    std::string note;   // why the step failed
    double rate = 0;    // multiply-accumulates per second
    uint64_t hits = 0;  // GPU hits that passed the CPU re-check
    double clockMhz = 0, powerW = 0;
    int maxTemp = -1;
};

void report(const Step& s, const char* label) {
    std::string line = std::string(label) + " " + describe(s.clocks) + ": ";
    if (s.rate > 0) {
        line += formatHashrate(s.rate);
        if (s.clockMhz > 0) line += " | " + format("%.0f MHz", s.clockMhz);
        if (s.powerW > 0) line += " " + format("%.0f W", s.powerW);
        if (s.maxTemp >= 0) line += " " + std::to_string(s.maxTemp) + "C";
        if (s.powerW > 0) line += " | " + formatHashrate(s.rate / s.powerW) + "/W";
        line += " | " + std::to_string(s.hits) + " hits checked | ";
    }
    line += s.stable ? "stable" : "FAILED: " + s.note;
    if (s.stable) log::info("tune", line);
    else log::warn("tune", line);
}

// Runs one benchmark step at `clocks` in a worker process while sampling the GPU's sensors.
Step runStep(const Config& cfg, const cuda::DeviceInfo& dev, const Clocks& clocks, int seconds, int tempLimit) {
    Step st;
    st.clocks = clocks;
    std::string err;
    if (!nvml::setCoreOffset(dev.pciBusId, clocks.core, err) || !nvml::setMemOffset(dev.pciBusId, clocks.mem, err)) {
        st.note = "cannot set the offsets: " + err;
        return st;
    }
    std::this_thread::sleep_for(std::chrono::seconds(2));

    std::vector<std::string> args = {"brsminer", "--pearl-tune-worker", std::to_string(seconds), "--gpu-id",
                                     std::to_string(dev.ordinal)};
    for (const auto& spec : gpuOption(cfg, "--gpu-extra-config")) {
        args.push_back("--gpu-extra-config");
        args.push_back(spec);
    }
    int fds[2];
    if (pipe(fds) != 0) {
        st.note = "cannot create a pipe";
        return st;
    }
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        execv("/proc/self/exe", argv.data());
        _exit(127);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        st.note = "cannot start the worker";
        return st;
    }

    std::string buf, result;
    std::deque<std::string> tail;  // the worker's last log lines, for failure reports
    bool measuring = false, eof = false, signalled = false;
    int samples = 0;
    double clockSum = 0, powerSum = 0;
    uint64_t deadline = nowMs() + (uint64_t(seconds) + 240) * 1000, lastSample = 0;
    auto stopWorker = [&](int sig, const std::string& why) {
        if (st.note.empty()) st.note = why;
        if (!signalled) kill(pid, sig);
        signalled = true;
        deadline = std::min(deadline, nowMs() + 15000);
    };
    while (!eof) {
        pollfd p{fds[0], POLLIN, 0};
        if (poll(&p, 1, 250) > 0) {
            char tmp[4096];
            const ssize_t n = read(fds[0], tmp, sizeof(tmp));
            if (n <= 0) {
                eof = true;
            } else {
                buf.append(tmp, size_t(n));
                size_t nl;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    std::string line = buf.substr(0, nl);
                    buf.erase(0, nl + 1);
                    if (line.rfind(kMeasuring, 0) == 0) {
                        measuring = true;
                    } else if (line.rfind(kResult, 0) == 0) {
                        result = line;
                    } else if (!line.empty()) {
                        tail.push_back(line);
                        if (tail.size() > 6) tail.pop_front();
                    }
                }
            }
        }
        const uint64_t ms = nowMs();
        if (ms - lastSample >= 1000) {
            lastSample = ms;
            Clocks now = clocks;
            nvml::getCoreOffset(dev.pciBusId, now.core);
            nvml::getMemOffset(dev.pciBusId, now.mem);
            if (!(now == clocks)) {
                st.external = true;
                stopWorker(SIGTERM, "another program changed the offsets to " + describe(now) +
                                        " (a GPU tool such as LACT?)");
            }
            nvml::Sensors s;
            if (nvml::readSensors(dev.pciBusId, s)) {
                st.maxTemp = std::max(st.maxTemp, s.temperature);
                if (measuring && s.coreClockMhz > 0 && s.powerWatts > 0) {
                    clockSum += s.coreClockMhz;
                    powerSum += s.powerWatts;
                    ++samples;
                }
                if (s.temperature >= tempLimit) {
                    st.hot = true;
                    stopWorker(SIGTERM, "GPU reached " + std::to_string(s.temperature) + "C (limit " +
                                            std::to_string(tempLimit) + "C)");
                }
            }
        }
        if (g_stop) stopWorker(SIGINT, "interrupted");
        if (ms > deadline) {
            if (st.note.empty()) st.note = "the worker stopped responding (GPU hang)";
            kill(pid, SIGKILL);
            deadline = UINT64_MAX;
        }
    }
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (samples > 0) {
        st.clockMhz = clockSum / samples;
        st.powerW = powerSum / samples;
    }
    if (!st.note.empty()) return st;

    const std::string last = tail.empty() ? std::string() : " (" + tail.back() + ")";
    unsigned long long hits = 0;
    double rate = 0;
    if (WIFSIGNALED(status)) {
        st.note = "the worker crashed with signal " + std::to_string(WTERMSIG(status)) + last;
    } else if (result.rfind(std::string(kResult) + " fail ", 0) == 0) {
        st.note = result.substr(std::strlen(kResult) + 6);
    } else if (WEXITSTATUS(status) != 0 ||
               std::sscanf(result.c_str(), "TUNE-RESULT ok rate=%lf hits=%llu", &rate, &hits) != 2) {
        st.note = "the worker exited with status " + std::to_string(WEXITSTATUS(status)) + last;
    } else {
        st.stable = true;
        st.rate = rate;
        st.hits = hits;
    }
    return st;
}

// After a failed step: back to the original offsets, and give the driver time to recover.
void recover(const cuda::DeviceInfo& dev, const Clocks& original) {
    std::string err;
    nvml::setCoreOffset(dev.pciBusId, original.core, err);
    nvml::setMemOffset(dev.pciBusId, original.mem, err);
    std::this_thread::sleep_for(std::chrono::seconds(10));
}

int& knob(Clocks& c, bool core) { return core ? c.core : c.mem; }
int knob(const Clocks& c, bool core) { return core ? c.core : c.mem; }

struct Sweep {
    std::vector<Step> steps;
    int failAt = INT_MIN;  // first offset that failed, INT_MIN = none
    bool aborted = false;  // interrupted, or another program changed the clocks
};

// Walks one clock (core or memory) from `start` toward `end` in `step` MHz (negative =
// downward), the other clock held at `base`. Stops at the first failure, after 3 steps with
// no gain, or at the temperature limit.
Sweep sweep(const Config& cfg, const cuda::DeviceInfo& dev, const std::string& label, Clocks base, bool core,
            int start, int end, int step, int seconds, int tempLimit, const Clocks& original) {
    Sweep sw;
    double best = 0;
    int flat = 0;
    for (int v = start; step > 0 ? v <= end : v >= end; v += step) {
        knob(base, core) = v;
        Step s = runStep(cfg, dev, base, seconds, tempLimit);
        report(s, label.c_str());
        if (g_stop || s.external) {
            sw.aborted = true;
            return sw;
        }
        sw.steps.push_back(s);
        if (!s.stable) {
            if (!s.hot) sw.failAt = v;
            recover(dev, original);
            break;
        }
        if (s.rate > best * (2 - kPlateauTolerance)) {
            flat = 0;
        } else if (++flat >= 3) {
            log::info("tune", label + ": no gain over the last 3 steps; stopping");
            break;
        }
        best = std::max(best, s.rate);
    }
    return sw;
}

// The value closest to the start (the smallest change) that is within 0.3% of the fastest
// stable step, keeping one step of margin before the first failure: extra MHz without extra
// speed is only risk.
int pick(const Sweep& sw, bool core, int step) {
    auto allowed = [&](const Step& s) {
        return s.stable && (sw.failAt == INT_MIN || (sw.failAt - knob(s.clocks, core)) * (step > 0 ? 1 : -1) >=
                                                        2 * std::abs(step));
    };
    double top = 0;
    for (const auto& s : sw.steps)
        if (allowed(s)) top = std::max(top, s.rate);
    for (const auto& s : sw.steps)
        if (allowed(s) && s.rate >= top * kPlateauTolerance) return knob(s.clocks, core);
    return knob(sw.steps.front().clocks, core);
}

// Tunes one GPU: memory first (with the core at offset 0), then the core with the chosen memory
// offset, so the core's stability is tested in its final conditions. Returns false when no
// stable setting was confirmed.
bool tuneDevice(const Config& cfg, const cuda::DeviceInfo& dev, size_t index, Step& chosen, Step& stock) {
    const std::string tag = "GPU" + std::to_string(dev.ordinal);
    const int coreStep = cfg.pearlTuneStep, memStep = cfg.pearlTuneMemStep, seconds = cfg.pearlTuneTime;
    Clocks original;
    nvml::getCoreOffset(dev.pciBusId, original.core);
    nvml::getMemOffset(dev.pciBusId, original.mem);
    int lo = 0, hi = 0, coreMax = cfg.pearlTuneMax, memMin = cfg.pearlTuneMemMin;
    if (nvml::getCoreOffsetRange(dev.pciBusId, lo, hi)) coreMax = std::min(coreMax, hi);
    if (nvml::getMemOffsetRange(dev.pciBusId, lo, hi)) memMin = std::max(memMin, lo);

    const auto temps = gpuOption(cfg, "--gpu-off-temperature");
    const auto& tempRaw = temps.size() == 1 ? temps[0] : (index < temps.size() ? temps[index] : std::string());
    const int tempLimit = tempRaw.empty() ? kDefaultTempLimit : std::atoi(tempRaw.c_str());

    const auto limits = gpuOption(cfg, "--gpu-plimit0");
    const auto& plimit = limits.size() == 1 ? limits[0] : (index < limits.size() ? limits[index] : std::string());
    if (!plimit.empty()) {
        std::string err;
        if (nvml::setPowerLimit(dev.pciBusId, std::atoi(plimit.c_str()), err))
            log::info("tune", tag + ": power limit " + plimit + " W");
        else
            log::warn("tune", tag + ": cannot set the power limit: " + err);
    }
    log::notice("tune", tag + " " + dev.name + ": now " + describe(original) + "; trying memory 0 to " +
                            signedMhz(memMin) + " in " + std::to_string(memStep) + " MHz steps, then core 0 to " +
                            signedMhz(coreMax) + " in " + std::to_string(coreStep) + " MHz steps, " +
                            std::to_string(seconds) + " s each (stop at " + std::to_string(tempLimit) + "C)");

    // A cold GPU clocks higher than a warm one; let the temperature settle before measuring.
    log::info("tune", tag + ": warming up for " + std::to_string(kWarmupSeconds) + " s at the current offsets");
    Step warm = runStep(cfg, dev, original, kWarmupSeconds, tempLimit);
    if (g_stop || warm.external) return false;
    if (!warm.stable) {
        report(warm, (tag + " warm-up").c_str());
        recover(dev, original);
    }

    // The offsets the GPU runs at today, for comparison.
    Step baseline;
    if (!(original == Clocks{})) {
        baseline = runStep(cfg, dev, original, seconds, tempLimit);
        report(baseline, (tag + " current").c_str());
        if (g_stop || baseline.external) return false;
        if (!baseline.stable) recover(dev, original);
    }

    // Memory: Pearl barely uses VRAM, so a lower memory clock leaves more of the power limit to the core.
    Clocks best{0, original.mem};
    if (memStep > 0) {
        Sweep mem = sweep(cfg, dev, tag + " memory step", Clocks{}, false, 0, memMin, -memStep, seconds, tempLimit,
                          original);
        if (mem.aborted) return false;
        if (mem.steps.empty() || !mem.steps[0].stable) {
            log::error("tune", tag + ": Pearl is not stable even at offsets 0; check cooling and the power supply");
            return false;
        }
        stock = mem.steps[0];
        best.mem = pick(mem, false, -memStep);
        log::info("tune", tag + ": memory offset " + signedMhz(best.mem) + " chosen");
    }

    Sweep core = sweep(cfg, dev, tag + " core step", best, true, 0, coreMax, coreStep, seconds, tempLimit, original);
    if (core.aborted) return false;
    if (core.steps.empty() || !core.steps[0].stable) {
        log::error("tune", tag + ": Pearl is not stable at " + describe(best) + "; check cooling and the power supply");
        return false;
    }
    if (memStep == 0) stock = core.steps[0];
    if (baseline.stable) stock = baseline;
    best.core = pick(core, true, coreStep);

    // Confirm with a run twice as long. On failure, step the core down, then fall back to memory offset 0.
    while (!g_stop) {
        log::info("tune", tag + ": confirming " + describe(best) + " for " + std::to_string(2 * seconds) + " s");
        Step c = runStep(cfg, dev, best, 2 * seconds, tempLimit);
        report(c, (tag + " confirm").c_str());
        if (c.stable) {
            chosen = c;
            return true;
        }
        if (g_stop || c.hot || c.external) return false;
        recover(dev, original);
        if (best.core > 0) best.core = std::max(0, best.core - coreStep);
        else if (memStep > 0 && best.mem != 0) best.mem = 0;
        else return false;
    }
    return false;
}

}  // namespace

int runPearlTuneWorker(const Config& cfg) {
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    const auto ids = gpuOption(cfg, "--gpu-id");
    const int ordinal = ids.empty() ? 0 : std::atoi(ids[0].c_str());
    auto fail = [](int code, const std::string& why) {
        std::printf("%s fail %s\n", kResult, why.c_str());
        std::fflush(stdout);
        return code;
    };
    if (!pearlKernelSelfTest(ordinal)) return fail(3, "the kernel check failed before mining");

    pearl::EngineOptions opts;
    opts.cpuThreads = std::max(2, std::min(16, platform::cpu().logical / 2));
    for (const auto& spec : gpuOption(cfg, "--gpu-extra-config")) pearl::applyExtraConfig(spec, opts);
    pearl::Engine engine(ordinal, opts);
    std::string err;
    if (!engine.init(err)) return fail(4, "Pearl engine: " + err);

    // A synthetic job whose share target gives about two hits per round, so the
    // CPU re-checks a steady stream of GPU results.
    Job job;
    job.jobId = "tune";
    job.header.resize(76);
    std::random_device rd;
    for (auto& b : job.header) b = uint8_t(rd());
    job.certVersion = 3;
    job.difficulty = 1;
    const double tiles = double(opts.m) * opts.n / (opts.cfg.h() * opts.cfg.w());
    const double work = double(opts.cfg.h()) * opts.cfg.w() * double(opts.cfg.dotLength());
    const int bit = std::clamp(int(std::lround(257 - std::log2(tiles) - std::log2(work))), 0, 255);
    job.target512[31 - bit / 8] = uint8_t(1u << (bit % 8));

    uint64_t hits = 0;
    auto submit = [&](Share&&) { ++hits; };
    auto current = [] { return !g_stop.load(); };
    const uint64_t seconds = uint64_t(cfg.pearlTuneWorker);
    const uint64_t warmupMs = std::min<uint64_t>(15, seconds / 4) * 1000;  // job setup, clocks and fans settle
    const uint64_t t0 = nowMs();
    uint64_t measureStart = 0, macs = 0, hitsBefore = 0;
    while (!g_stop) {
        const uint64_t now = nowMs();
        if (!measureStart && now - t0 >= warmupMs) {
            measureStart = now;
            hitsBefore = hits;
            std::printf("%s\n", kMeasuring);
            std::fflush(stdout);
        }
        if (measureStart && now - measureStart >= seconds * 1000) break;
        err.clear();
        const uint64_t done = engine.mineRound(job, current, submit, err);
        if (!err.empty()) return fail(4, "GPU error: " + err);
        if (measureStart) macs += done;
    }
    if (g_stop) return fail(130, "interrupted");
    const double elapsed = double(nowMs() - measureStart) / 1000.0;

    if (engine.verifyFailures() > 0)
        return fail(2, std::to_string(engine.verifyFailures()) + " GPU hits failed the CPU check");
    if (!pearlKernelSelfTest(ordinal)) return fail(3, "the kernel check failed after mining");
    std::printf("%s ok rate=%.6e hits=%llu\n", kResult, double(macs) / elapsed,
                static_cast<unsigned long long>(hits - hitsBefore));
    std::fflush(stdout);
    return 0;
}

int runPearlTune(const Config& cfg) {
    if (!platform::isRoot()) {
        log::error("tune", "--pearl-tune changes GPU clocks and needs root: run it with sudo");
        return 1;
    }
    if (!nvml::available()) {
        log::error("tune", "NVML (libnvidia-ml) is not available");
        return 1;
    }
    std::string err;
    auto all = cuda::devices(err);
    std::vector<cuda::DeviceInfo> devs;
    const auto ids = gpuOption(cfg, "--gpu-id");
    for (const auto& d : all)
        if (ids.empty() || std::find(ids.begin(), ids.end(), std::to_string(d.ordinal)) != ids.end())
            devs.push_back(d);
    if (devs.empty()) {
        log::error("tune", "No CUDA GPU to tune" + (err.empty() ? std::string() : ": " + err));
        return 1;
    }
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    log::notice("tune", "Pearl clock offset sweep. Each step mines a test job; Ctrl+C stops and restores the clocks.");

    std::string coreList, memList;
    bool allOk = true;
    for (size_t i = 0; i < devs.size() && !g_stop; ++i) {
        Clocks keep;  // a GPU that cannot be tuned keeps the offsets it had before
        nvml::getCoreOffset(devs[i].pciBusId, keep.core);
        nvml::getMemOffset(devs[i].pciBusId, keep.mem);
        Step chosen, stock;
        const bool ok = tuneDevice(cfg, devs[i], i, chosen, stock);
        const std::string tag = "GPU" + std::to_string(devs[i].ordinal);
        const Clocks use = ok && !(stock.clocks == keep && stock.rate >= chosen.rate) ? chosen.clocks : keep;
        coreList += (i ? "," : "") + std::to_string(use.core);
        memList += (i ? "," : "") + std::to_string(use.mem);
        if (!ok) {
            allOk = false;
            continue;
        }
        if (stock.clocks == keep && stock.rate >= chosen.rate) {
            log::notice("tune", tag + ": the current " + describe(keep) + " is already as fast (" +
                                    formatHashrate(stock.rate) + "); keep it");
            continue;
        }
        const double gain = stock.rate > 0 ? (chosen.rate / stock.rate - 1) * 100 : 0;
        log::notice("tune", tag + " best Pearl setting " + describe(chosen.clocks) + ": " +
                                formatHashrate(chosen.rate) +
                                (chosen.powerW > 0 ? format(" at %.0f W", chosen.powerW) : "") + " (" +
                                describe(stock.clocks) + ": " + formatHashrate(stock.rate) +
                                format(", %+.1f%%)", gain));
    }
    nvml::resetAll();  // the original offsets and power limits
    if (g_stop) {
        log::warn("tune", "Sweep interrupted; clocks restored");
        return 130;
    }
    std::string plimits;
    if (auto it = cfg.gpuOptions.find("--gpu-plimit0"); it != cfg.gpuOptions.end())
        plimits = " --gpu-plimit0 " + it->second;
    log::notice("tune", "Mine Pearl with:" + plimits + " --gpu-coffset0 " + coreList + " --gpu-moffset0 " + memList);
    return allOk ? 0 : 1;
}

}  // namespace brs
