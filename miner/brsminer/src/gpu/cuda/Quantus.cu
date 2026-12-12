// Quantus QPoW nonce search on NVIDIA GPUs.

#include <cuda_runtime.h>

#include "gpu/CudaBackend.h"
#include "hash/Qpow.h"

namespace brs::cuda {

namespace {

constexpr uint32_t kMaxCandidates = 1024;
constexpr uint32_t kThreads = 256;

__constant__ uint64_t c_mid[12];
__constant__ uint64_t c_target0;

__device__ __forceinline__ uint32_t bswap32(uint32_t v) { return __byte_perm(v, 0, 0x0123); }

__global__ void __launch_bounds__(kThreads) qpowSearch(uint64_t start, uint32_t iters, uint32_t* count,
                                                       uint64_t* out) {
    const uint64_t stride = uint64_t(gridDim.x) * blockDim.x;
    uint64_t counter = start + uint64_t(blockIdx.x) * blockDim.x + threadIdx.x;
    for (uint32_t i = 0; i < iters; ++i, counter += stride) {
        uint64_t s[12];
#pragma unroll
        for (int k = 0; k < 12; ++k) s[k] = c_mid[k];
        // nonce[56..63] holds the big-endian counter -> words 6 and 7 of block 2.
        const uint32_t w[8] = {0, 0, 0, 0, 0, 0, bswap32(uint32_t(counter >> 32)), bswap32(uint32_t(counter))};
        qpow::finishFirstSqueeze(s, w);
        const uint64_t word0 = qpow::bswap64(poseidon2::canonical(s[0]));
        if (word0 <= c_target0) {
            uint32_t idx = atomicAdd(count, 1u);
            if (idx < kMaxCandidates) out[idx] = counter;
        }
    }
}

class CudaQuantusSearcher : public QuantusSearcher {
public:
    bool init(int ordinal, std::string& err) {
        ordinal_ = ordinal;
        if (!check(cudaSetDevice(ordinal), err)) return false;
        // Sleep in stream syncs instead of spinning a CPU core through every batch.
        if (cudaSetDeviceFlags(cudaDeviceScheduleBlockingSync) != cudaSuccess) cudaGetLastError();
        cudaDeviceProp p{};
        cudaGetDeviceProperties(&p, ordinal);
        blocks_ = uint32_t(p.multiProcessorCount) * 8;
        cudaDeviceSetCacheConfig(cudaFuncCachePreferL1);
        return check(cudaMalloc(&dCount_, sizeof(uint32_t)), err) &&
               check(cudaMalloc(&dOut_, sizeof(uint64_t) * kMaxCandidates), err) &&
               check(cudaMallocHost(&hCount_, sizeof(uint32_t)), err) &&
               check(cudaMallocHost(&hOut_, sizeof(uint64_t) * kMaxCandidates), err) &&
               check(cudaStreamCreateWithFlags(&stream_, cudaStreamNonBlocking), err);
    }

    ~CudaQuantusSearcher() override {
        cudaSetDevice(ordinal_);
        if (stream_) cudaStreamDestroy(stream_);
        cudaFree(dCount_);
        cudaFree(dOut_);
        cudaFreeHost(hCount_);
        cudaFreeHost(hOut_);
    }

    void setWork(const uint64_t midstate[12], uint64_t targetWord0) override {
        cudaSetDevice(ordinal_);
        cudaMemcpyToSymbolAsync(c_mid, midstate, sizeof(uint64_t) * 12, 0, cudaMemcpyHostToDevice, stream_);
        cudaMemcpyToSymbolAsync(c_target0, &targetWord0, sizeof(uint64_t), 0, cudaMemcpyHostToDevice, stream_);
    }

    bool search(uint64_t start, uint64_t count, std::vector<uint64_t>& candidates, uint64_t& searched,
                std::string& err) override {
        cudaSetDevice(ordinal_);
        const uint64_t perLaunch = uint64_t(blocks_) * kThreads;
        const uint32_t iters = uint32_t(count == 0 ? 1 : (count + perLaunch - 1) / perLaunch);
        searched = uint64_t(iters) * perLaunch;
        cudaMemsetAsync(dCount_, 0, sizeof(uint32_t), stream_);
        qpowSearch<<<blocks_, kThreads, 0, stream_>>>(start, iters, dCount_, dOut_);
        cudaMemcpyAsync(hCount_, dCount_, sizeof(uint32_t), cudaMemcpyDeviceToHost, stream_);
        cudaMemcpyAsync(hOut_, dOut_, sizeof(uint64_t) * kMaxCandidates, cudaMemcpyDeviceToHost, stream_);
        if (!check(cudaStreamSynchronize(stream_), err)) return false;
        uint32_t n = *hCount_ < kMaxCandidates ? *hCount_ : kMaxCandidates;
        candidates.assign(hOut_, hOut_ + n);
        return true;
    }

    uint64_t launchSize() const override { return uint64_t(blocks_) * kThreads; }

private:
    int ordinal_ = 0;
    uint32_t blocks_ = 0;
    uint32_t* dCount_ = nullptr;
    uint64_t* dOut_ = nullptr;
    uint32_t* hCount_ = nullptr;
    uint64_t* hOut_ = nullptr;
    cudaStream_t stream_ = nullptr;

    static bool check(cudaError_t rc, std::string& err) {
        if (rc == cudaSuccess) return true;
        err = cudaGetErrorString(rc);
        return false;
    }
};

}  // namespace

std::unique_ptr<QuantusSearcher> QuantusSearcher::create(int ordinal, std::string& err) {
    auto s = std::make_unique<CudaQuantusSearcher>();
    if (!s->init(ordinal, err)) return nullptr;
    return s;
}

}  // namespace brs::cuda
