#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Util.h"

namespace brs {

// Wire protocol a pool speaks for a given algorithm family.
enum class Protocol {
    Bitcoin,     // stratum v1: mining.subscribe / notify / submit, 80-byte header
    CryptoNote,  // JSON-RPC login / job / submit (RandomX family)
    QuantusRpc,  // JSON-RPC login / job / submit with a 64-byte nonce (Quantus QPoW)
    PearlObject, // Pearl pools' object dialect: notify {header, target}, submit {plain_proof}
    VerusStratum,// Zcash-style stratum (set_target, 140-byte header + 1344-byte solution)
};

enum class Impl {
    None,      // listed for compatibility, no hashing backend in this build
    Yespower,  // yespower 1.0 / yescrypt 0.5 (via the yespower library)
    RandomX,
    Quantus,   // QPoW (Poseidon2), NVIDIA GPU via CUDA
    Pearl,     // NoisyGEMM proof-of-useful-work, NVIDIA GPU via CUDA
    Verus,     // VerusHash 2.2 / 2.3 (Haraka512 + VerusCLHash): CPU with AES-NI / PCLMUL, and NVIDIA GPU
};

struct AlgoInfo {
    std::string name;
    bool cpu = false, gpuNvidia = false, gpuAmd = false, gpuIntel = false;  // backends listed by the spec
    Impl impl = Impl::None;
    Protocol protocol = Protocol::Bitcoin;
    double diffFactor = 1.0;  // pool difficulty scaling vs. Bitcoin diff1
    // yespower parameters (Impl::Yespower)
    int ypVersion = 10;  // 5 = yescrypt 0.5 compatible, 10 = yespower 1.0
    uint32_t ypN = 0, ypR = 0;
    std::string ypPers;
    bool ypPersNull = true;

    static AlgoInfo make(const char* name, bool c, bool g1, bool g2, bool g3, Impl impl, Protocol proto,
                         double factor) {
        AlgoInfo a;
        a.name = name;
        a.cpu = c;
        a.gpuNvidia = g1;
        a.gpuAmd = g2;
        a.gpuIntel = g3;
        a.impl = impl;
        a.protocol = proto;
        a.diffFactor = factor;
        return a;
    }

    // BRSMiner charges no developer fee on any algorithm.
    double devFee() const { return 0.0; }
    bool cpuMineable() const {
        return cpu && (impl == Impl::Yespower || impl == Impl::RandomX || impl == Impl::Verus);
    }
    bool gpuMineable() const { return impl == Impl::Quantus || impl == Impl::Pearl || (impl == Impl::Verus && gpuNvidia); }
    // Mined on both the CPU and the GPU when selected with --algorithm (no device given).
    bool cpuAndGpu() const { return cpuMineable() && gpuMineable(); }
};

const std::vector<AlgoInfo>& algorithms();
const AlgoInfo* findAlgorithm(const std::string& name);

// One per worker thread. Not thread-safe; each thread owns its own instance.
class Hasher {
public:
    virtual ~Hasher() = default;
    // Called before hashing a job whose seed differs from the last one seen.
    // Returns false if the backend cannot be prepared (e.g. out of memory).
    virtual bool setSeed(const Bytes& seed) { return true; }
    // Hash `len` bytes of `input` into a 32-byte digest.
    virtual void hash(const uint8_t* input, size_t len, uint8_t out[32]) = 0;
    // Optional shared lock held while a batch is hashed (RandomX dataset rebuilds).
    virtual void beginBatch() {}
    virtual void endBatch() {}
    // Optional pipelined hashing (RandomX): hashFirst starts input 0; each
    // hashNext starts the next input and returns the previous input's hash;
    // hashLast returns the final one. Inputs may be overwritten after each call.
    virtual bool pipelined() const { return false; }
    virtual void hashFirst(const uint8_t* input, size_t len) {}
    virtual void hashNext(const uint8_t* input, size_t len, uint8_t prevOut[32]) {}
    virtual void hashLast(uint8_t prevOut[32]) {}
};

struct HasherOptions {
    bool hugePages = true;
    bool use1GbPages = false;
    int initThreads = 0;  // threads for dataset build, 0 = all
    bool lightMode = false;  // xmr-llarp-client: RandomX without the 2 GB dataset
};

std::unique_ptr<Hasher> createHasher(const AlgoInfo& algo, const HasherOptions& opts);

// Releases shared backend resources (RandomX dataset) at shutdown.
void shutdownHashers();

// Runs known-answer tests for every implemented backend; returns true on success.
bool runSelfTest();
// GPU kernels versus the CPU reference on every CUDA device (in gpu/GpuMiner.cpp).
bool gpuSelfTest();
// The Pearl GPU kernel versus the CPU reference on one CUDA device.
bool pearlKernelSelfTest(int ordinal);

}  // namespace brs
