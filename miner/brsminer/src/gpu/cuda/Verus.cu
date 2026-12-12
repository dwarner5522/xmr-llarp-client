// VerusHash 2.2 / 2.3 nonce search on NVIDIA GPUs.
//
// Each thread hashes its own nonces. CLHash mutates up to 64 of the key's 552
// entries per hash, so instead of a private 8.8 KB key per thread, every block
// keeps the job's key once in shared memory and each thread records its own
// writes: a 552-bit "written" bitmap in shared memory plus up to 64 (entry,
// value) pairs in local memory. Reads go to the thread's copy when the bit is
// set, otherwise to the shared key. After each hash only the written bits are
// cleared.

#include <cuda_runtime.h>

#include <vector>

#include "gpu/CudaBackend.h"
#include "gpu/cuda/VerusCore.h"

namespace brs::cuda {

namespace {

using verus_core::V128;

constexpr uint32_t kMaxCandidates = 1024;
#ifndef VERUS_THREADS
#define VERUS_THREADS 256
#endif
#ifndef VERUS_MIN_BLOCKS
#define VERUS_MIN_BLOCKS 1
#endif
constexpr int kThreads = VERUS_THREADS;
constexpr int kBitWords = (verus_core::kKeyEntries + 31) / 32;  // 18

// Copy-on-write view of the key: reads come from the thread's own copy (global
// memory) when the entry was written during this hash, otherwise from the
// block's shared copy of the job key.
struct OverlayKey {
    const V128* base;   // job key (shared memory)
    uint32_t* bits;     // this thread's bitmap words, kThreads apart (shared memory)
    V128* own;          // this thread's key entries (global memory, only written ones are valid)

    __device__ __forceinline__ bool written(int e) const { return (bits[(e >> 5) * kThreads] >> (e & 31)) & 1; }
    __device__ __forceinline__ V128 load(int e) const { return written(e) ? own[e] : base[e]; }
    __device__ __forceinline__ void store(int e, V128 v) {
        own[e] = v;
        bits[(e >> 5) * kThreads] |= 1u << (e & 31);
    }
    __device__ __forceinline__ void reset() {
#pragma unroll
        for (int w = 0; w < kBitWords; ++w) bits[w * kThreads] = 0;
    }
};

template <bool V23>
__global__ void __launch_bounds__(kThreads, VERUS_MIN_BLOCKS) verusSearch(const V128* __restrict__ gKey, const uint32_t* __restrict__ gT,
                                                        const V128* __restrict__ gState, uint32_t start,
                                                        uint32_t iters, uint64_t targetTop, uint32_t* count,
                                                        uint32_t* out, V128* __restrict__ gOwn) {
    __shared__ V128 sKey[verus_core::kKeyEntries];
    __shared__ uint32_t sT[1024];
    __shared__ uint32_t sBits[kBitWords * kThreads];
    for (int i = threadIdx.x; i < verus_core::kKeyEntries; i += kThreads) sKey[i] = gKey[i];
    for (int i = threadIdx.x; i < 1024; i += kThreads) sT[i] = gT[i];
    for (int w = 0; w < kBitWords; ++w) sBits[w * kThreads + threadIdx.x] = 0;
    __syncthreads();

    const V128 st0 = gState[0], st1 = gState[1], st2 = gState[2], st3 = gState[3];
    OverlayKey key;
    key.base = sKey;
    key.bits = sBits + threadIdx.x;
    key.own = gOwn + size_t(blockIdx.x * kThreads + threadIdx.x) * verus_core::kKeyEntries;

    const uint32_t stride = gridDim.x * kThreads;
    uint32_t counter = start + blockIdx.x * kThreads + threadIdx.x;
    for (uint32_t it = 0; it < iters; ++it, counter += stride) {
        // The nonce counter sits at bytes 43..46 of the state (final block offset 11).
        V128 s[4] = {st0, st1, st2, st3};
        s[2].hi = (s[2].hi & ~(0xFFFFFFFFull << 24)) | (uint64_t(counter) << 24);
        uint64_t h[4];
        verus_core::finish<V23, true>(key, s, 15, sT, h);
        key.reset();
        if (h[3] <= targetTop) {
            const uint32_t k = atomicAdd(count, 1u);
            if (k < kMaxCandidates) out[k] = counter;
        }
    }
}

class CudaVerusSearcher : public VerusSearcher {
public:
    bool init(int ordinal, std::string& err) {
        ordinal_ = ordinal;
        if (!check(cudaSetDevice(ordinal), err)) return false;
        if (cudaSetDeviceFlags(cudaDeviceScheduleBlockingSync) != cudaSuccess) cudaGetLastError();
        cudaDeviceProp p{};
        cudaGetDeviceProperties(&p, ordinal);
        int perSm = 0;
        // The kernel's shared memory (key, AES tables, write bitmaps) limits blocks per SM: ask for the largest carveout.
        cudaFuncSetAttribute(verusSearch<true>, cudaFuncAttributePreferredSharedMemoryCarveout, 100);
        cudaFuncSetAttribute(verusSearch<false>, cudaFuncAttributePreferredSharedMemoryCarveout, 100);
        cudaOccupancyMaxActiveBlocksPerMultiprocessor(&perSm, verusSearch<true>, kThreads, 0);
        blocks_ = uint32_t(p.multiProcessorCount) * uint32_t(perSm > 0 ? perSm : 1);
        std::vector<uint32_t> t(1024);
        verus_core::buildAesTables(t.data());
        return check(cudaMalloc(&dKey_, VerusSearcher::kKeyBytes), err) && check(cudaMalloc(&dT_, 4096), err) &&
               check(cudaMalloc(&dOwn_, launchSize() * VerusSearcher::kKeyBytes), err) &&
               check(cudaMalloc(&dState_, 64), err) && check(cudaMalloc(&dCount_, 4), err) &&
               check(cudaMalloc(&dOut_, 4 * kMaxCandidates), err) && check(cudaMallocHost(&hCount_, 4), err) &&
               check(cudaMallocHost(&hOut_, 4 * kMaxCandidates), err) &&
               check(cudaStreamCreateWithFlags(&stream_, cudaStreamNonBlocking), err) &&
               check(cudaMemcpy(dT_, t.data(), 4096, cudaMemcpyHostToDevice), err);
    }

    ~CudaVerusSearcher() override {
        cudaSetDevice(ordinal_);
        if (stream_) cudaStreamDestroy(stream_);
        cudaFree(dKey_);
        cudaFree(dT_);
        cudaFree(dState_);
        cudaFree(dOwn_);
        cudaFree(dCount_);
        cudaFree(dOut_);
        cudaFreeHost(hCount_);
        cudaFreeHost(hOut_);
    }

    bool setWork(const uint8_t state[64], const uint8_t* key, bool v23, uint64_t targetTop,
                 std::string& err) override {
        cudaSetDevice(ordinal_);
        v23_ = v23;
        targetTop_ = targetTop;
        return check(cudaMemcpyAsync(dState_, state, 64, cudaMemcpyHostToDevice, stream_), err) &&
               check(cudaMemcpyAsync(dKey_, key, VerusSearcher::kKeyBytes, cudaMemcpyHostToDevice, stream_), err) &&
               check(cudaStreamSynchronize(stream_), err);
    }

    bool search(uint32_t start, uint64_t count, std::vector<uint32_t>& candidates, uint64_t& searched,
                std::string& err) override {
        cudaSetDevice(ordinal_);
        const uint64_t perLaunch = launchSize();
        const uint32_t iters = uint32_t(count == 0 ? 1 : (count + perLaunch - 1) / perLaunch);
        searched = uint64_t(iters) * perLaunch;
        cudaMemsetAsync(dCount_, 0, 4, stream_);
        if (v23_)
            verusSearch<true><<<blocks_, kThreads, 0, stream_>>>(dKey_, dT_, dState_, start, iters, targetTop_,
                                                                 dCount_, dOut_, dOwn_);
        else
            verusSearch<false><<<blocks_, kThreads, 0, stream_>>>(dKey_, dT_, dState_, start, iters, targetTop_,
                                                                  dCount_, dOut_, dOwn_);
        if (!check(cudaGetLastError(), err)) return false;
        cudaMemcpyAsync(hCount_, dCount_, 4, cudaMemcpyDeviceToHost, stream_);
        cudaMemcpyAsync(hOut_, dOut_, 4 * kMaxCandidates, cudaMemcpyDeviceToHost, stream_);
        if (!check(cudaStreamSynchronize(stream_), err)) return false;
        const uint32_t n = *hCount_ < kMaxCandidates ? *hCount_ : kMaxCandidates;
        candidates.assign(hOut_, hOut_ + n);
        return true;
    }

    uint64_t launchSize() const override { return uint64_t(blocks_) * kThreads; }

private:
    int ordinal_ = 0;
    uint32_t blocks_ = 0;
    bool v23_ = true;
    uint64_t targetTop_ = 0;
    V128* dKey_ = nullptr;
    uint32_t* dT_ = nullptr;
    V128* dState_ = nullptr;
    V128* dOwn_ = nullptr;  // per-thread key entries
    uint32_t* dCount_ = nullptr;
    uint32_t* dOut_ = nullptr;
    uint32_t* hCount_ = nullptr;
    uint32_t* hOut_ = nullptr;
    cudaStream_t stream_ = nullptr;

    static bool check(cudaError_t rc, std::string& err) {
        if (rc == cudaSuccess) return true;
        err = cudaGetErrorString(rc);
        return false;
    }
};

}  // namespace

std::unique_ptr<VerusSearcher> VerusSearcher::create(int ordinal, std::string& err) {
    auto s = std::make_unique<CudaVerusSearcher>();
    if (!s->init(ordinal, err)) return nullptr;
    return s;
}

}  // namespace brs::cuda
