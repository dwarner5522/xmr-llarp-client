#pragma once

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Config.h"
#include "PoolManager.h"
#include "gpu/Nvml.h"

namespace brs {

struct GpuInfo {
    int id = 0;               // CUDA ordinal (the --gpu-id value)
    std::string name;
    std::string pciBusId;
    int block = -1;           // algorithm block being mined, -1 = idle
    bool paused = false;      // thermal pause (--gpu-off-temperature)
    double hashrate10s = 0;
    double hashrate60s = 0;
    uint64_t hashes = 0;
    nvml::Sensors sensors;
};

// GPU workers. Each device mines the first GPU algorithm block that has an
// active job (so later blocks act as a periodic fallback, as on the CPU side).
class GpuMiner {
public:
    GpuMiner(const Config& cfg, std::vector<PoolManager*> pools, std::atomic<uint64_t>& jobVersion);
    ~GpuMiner();

    // Returns false with `err` set when GPU blocks exist but no device can mine them.
    bool start(std::string& err);
    void stop();
    bool active() const { return !devices_.empty(); }

    void sample();
    std::vector<GpuInfo> devices() const;
    double blockHashrate(int block, int windowSec) const;
    double totalHashrate(int windowSec) const;
    uint64_t maxStallMs() const;

private:
    struct Device {
        int ordinal = 0;
        std::string name, pciBusId;
        int intensity = 0;        // --gpu-intensity: 0 = auto, <= 31 = scale, > 31 = raw nonces per batch
        int offTemperature = 0;   // --gpu-off-temperature, 0 = off
        std::thread thread;
        std::atomic<uint64_t> hashes{0};
        std::atomic<int> block{-1};
        std::atomic<bool> paused{false};
        std::atomic<uint64_t> heartbeat{0};
        std::deque<std::pair<uint64_t, uint64_t>> samples;
        nvml::Sensors sensors;
    };

    const Config& cfg_;
    std::vector<PoolManager*> pools_;
    std::atomic<uint64_t>& jobVersion_;
    std::vector<int> chain_;  // GPU block indices in priority order
    std::vector<std::unique_ptr<Device>> devices_;
    std::atomic<bool> running_{false};
    mutable std::mutex sampleMutex_;

    void work(Device& d);
    std::shared_ptr<Job> pickJob() const;
    void applyOverclock(const Device& d, size_t index);
};

// Whether an algorithm block runs on the GPU in this build.
bool blockUsesGpu(const AlgoBlock& b);

}  // namespace brs
