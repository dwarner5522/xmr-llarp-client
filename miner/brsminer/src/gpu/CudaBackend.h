#pragma once

// Plain C++ interface to the CUDA backend (implemented in src/gpu/cuda/*.cu).
// When BRSMiner is built without CUDA, the stubs in CudaStub.cpp report that no
// CUDA devices are available.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace brs::cuda {

struct DeviceInfo {
    int ordinal = 0;
    std::string name;
    std::string pciBusId;  // "0000:01:00.0"
    uint64_t memory = 0;
    int smCount = 0;
    int major = 0, minor = 0;
};

bool compiledIn();
std::vector<DeviceInfo> devices(std::string& err);

// Searches Quantus nonces on one GPU. The 64-byte nonce is
//   [0..31]  fixed per job (extranonce, salt)  -> folded into the midstate
//   [32..55] zero
//   [56..63] big-endian 64-bit counter         -> searched by the kernel
class QuantusSearcher {
public:
    virtual ~QuantusSearcher() = default;
    static std::unique_ptr<QuantusSearcher> create(int ordinal, std::string& err);

    // midstate: sponge state after the header and nonce[0..31].
    // targetWord0: most significant 64 bits of the share target; the kernel
    // reports every counter whose hash word 0 is <= it (the host does the exact check).
    virtual void setWork(const uint64_t midstate[12], uint64_t targetWord0) = 0;
    // Searches at least `count` counters from startCounter (rounded up to whole
    // launches); `searched` receives the number actually covered.
    virtual bool search(uint64_t startCounter, uint64_t count, std::vector<uint64_t>& candidates,
                        uint64_t& searched, std::string& err) = 0;
    // Counters per search call at intensity 1 (one launch wave).
    virtual uint64_t launchSize() const = 0;
};

// Searches VerusHash 2.2 / 2.3 nonces on one GPU: the 32-bit counter in the
// final partial block (state bytes 43..46). The host prepares the work with
// verus::Hasher (sponge state after the fixed prefix, with FillExtra applied,
// and the job's key) and re-checks every candidate on the CPU.
class VerusSearcher {
public:
    static constexpr size_t kKeyBytes = 8832;
    virtual ~VerusSearcher() = default;
    static std::unique_ptr<VerusSearcher> create(int ordinal, std::string& err);

    // targetTop: most significant 64 bits of the share target; the kernel reports
    // every counter whose hash's top 64 bits are <= it.
    virtual bool setWork(const uint8_t state[64], const uint8_t* key, bool v23, uint64_t targetTop,
                         std::string& err) = 0;
    // Searches at least `count` counters from `start` (whole launches; the caller
    // keeps start + searched within 2^32).
    virtual bool search(uint32_t start, uint64_t count, std::vector<uint32_t>& candidates, uint64_t& searched,
                        std::string& err) = 0;
    virtual uint64_t launchSize() const = 0;
};

// Pinned host buffers of one round slot (the per-round A side), filled by the
// CPU before staging.
struct PearlHostSlot {
    int8_t* a = nullptr;        // m x k
    int8_t* aL = nullptr;       // m x rank
    uint32_t* aPerm = nullptr;  // k (first, second) pairs
};

// Pearl NoisyGEMM search on one GPU. B's noise depends only on the job and B's
// commitment, so B (n x k) is fixed and noised once per job, while each round
// brings a fresh, smaller A (m x k). Rounds live in slots so the next round's
// upload and noise (copy stream) overlap the current GEMM (compute stream).
// Rows are searched in slices so a new job can interrupt a round, and searches
// are queued so the GPU never waits for the host between them.
class PearlSearcher {
public:
    virtual ~PearlSearcher() = default;
    // m: multiple of 256, n: multiple of 128, rank: 128, k / rank: multiple of 16.
    // slots: round slots (>= 2); queueDepth: searches that can be queued at once.
    static std::unique_ptr<PearlSearcher> create(int ordinal, uint32_t m, uint32_t n, uint32_t k, uint32_t rank,
                                                 int slots, int queueDepth, std::string& err);

    // Uploads the job's B (n x k) and its noise factors (bR: n x rank, bPerm: k pairs)
    // and builds the noised B. Synchronous, and only with no search queued.
    virtual bool setB(const int8_t* bt, const int8_t* bR, const uint32_t* bPerm, std::string& err) = 0;
    virtual PearlHostSlot hostSlot(int slot) = 0;
    // Asynchronously copies the slot's A side (only the first aBytes of A, when
    // the rest is unchanged on the device) and builds the noised A. The slot must
    // have no search queued.
    virtual bool stage(int slot, size_t aBytes, std::string& err) = 0;
    // Queues a search of output rows [rowBegin, rowBegin + rows) (multiples of
    // 256) of the slot's round against every column, after the slot's staging.
    virtual bool launch(int slot, uint32_t rowBegin, uint32_t rows, const uint8_t aSeed[32],
                        const uint8_t boundLE[32], std::string& err) = 0;
    // Waits for the oldest queued search. Hits are the (row, col) offsets of
    // qualifying jackpot tiles (rows row + {0,8,..,56}, columns col + {0,1,8,9,..,56,57}).
    virtual bool collect(std::vector<std::pair<uint32_t, uint32_t>>& hits, std::string& err) = 0;
    // launch() + collect(), with nothing else queued.
    bool search(int slot, uint32_t rowBegin, uint32_t rows, const uint8_t aSeed[32], const uint8_t boundLE[32],
                std::vector<std::pair<uint32_t, uint32_t>>& hits, std::string& err) {
        return launch(slot, rowBegin, rows, aSeed, boundLE, err) && collect(hits, err);
    }
};

}  // namespace brs::cuda
