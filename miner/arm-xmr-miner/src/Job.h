#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "Util.h"

namespace axm {

// A unit of RandomX work handed to the worker threads. Immutable once
// published, except for the shared nonce counter.
struct Job {
    uint64_t seq = 0;            // process-wide unique id
    std::string jobId;           // pool job id

    Bytes blob;                  // hashing blob with a nonce slot
    size_t nonceOffset = 39;     // offset of the 4-byte little-endian nonce
    uint32_t nonceFixed = 0;     // bits forced by the pool (nicehash mode)
    uint32_t nonceMask = 0xFFFFFFFF;

    U256 target;                 // share if hash (little-endian) <= target
    double difficulty = 0;
    Bytes seed;                  // RandomX seed hash (32 bytes)
    uint64_t height = 0;

    mutable std::atomic<uint64_t> nonceCounter{0};
    mutable std::atomic<bool> exhausted{false};

    uint64_t nonceSpace() const { return uint64_t(nonceMask) + 1; }
    uint32_t nonceAt(uint64_t counter) const { return nonceFixed | (uint32_t(counter) & nonceMask); }
};

struct Share {
    uint64_t jobSeq = 0;
    std::string jobId;
    uint32_t nonce = 0;
    uint8_t hash[32];
    double difficulty = 0;       // actual difficulty of the found hash
};

// Where worker threads get jobs from and send shares to (a pool, or the benchmark).
class JobSource {
public:
    virtual ~JobSource() = default;
    virtual std::shared_ptr<Job> currentJob() const = 0;
    virtual void submit(const Share& share) = 0;
};

}  // namespace axm
