// Pearl (PRL) NoisyGEMM search on NVIDIA GPUs (sm_80+ int8 tensor cores).
//
// B (n x k) and its noise are uploaded once per job; each round uploads a
// fresh A (m x k) plus its noise factors. The GPU adds the noise and runs an
// int8 GEMM built on CUTLASS's multistage mainloop (256x128x64 threadblocks,
// 64x64 warps, m16n8k32 MMAs).
//
// Jackpot tiles are thread-owned: in a 64x64 warp tile each thread holds the
// 8 x 16 accumulators at rows g + {0,8,..,56} and columns 2t + {0,1,8,9,..,56,57}
// (g = lane / 4, t = lane % 4), which is a valid Pearl periodic pattern. After
// every `rank` steps along k the thread XORs its accumulators (read right
// behind the MMAs that produce them) and folds the result into its 16-word
// jackpot (jackpot[c % 16] = rotl(jackpot[c % 16], 13) ^ x), kept in shared
// memory. At the end each jackpot is hashed with keyed BLAKE3 and compared, as
// a little-endian 256-bit number, against the share bound.

#include <cuda_runtime.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "cutlass/gemm/device/gemm.h"
#include "cutlass/gemm/threadblock/default_mma.h"
#include "gpu/CudaBackend.h"
#include "gpu/cuda/pearl_mma_multistage.h"

namespace brs::cuda {

namespace {

constexpr int kMaxHits = 256;
constexpr int BM = 256, BN = 128, BK = 64, STAGES = 3, WM = 64, WN = 64;

struct Hit {
    uint32_t row, col;
};

// ---------------------------------------------------------------------------
// BLAKE3 single-block keyed hash (64-byte message)
// ---------------------------------------------------------------------------
__device__ __forceinline__ uint32_t rotr(uint32_t x, int n) { return __funnelshift_r(x, x, n); }

__device__ __forceinline__ void g(uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d, uint32_t x, uint32_t y) {
    a = a + b + x;
    d = rotr(d ^ a, 16);
    c = c + d;
    b = rotr(b ^ c, 12);
    a = a + b + y;
    d = rotr(d ^ a, 8);
    c = c + d;
    b = rotr(b ^ c, 7);
}

__device__ void blake3Keyed64(const uint32_t key[8], const uint32_t msg[16], uint32_t out[8]) {
    constexpr uint8_t perm[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};
    uint32_t m[16];
#pragma unroll
    for (int i = 0; i < 16; ++i) m[i] = msg[i];
    uint32_t v[16] = {key[0], key[1], key[2], key[3], key[4], key[5], key[6], key[7],
                      0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
                      0, 0, 64, 1 | 2 | 8 | 16};  // counter 0, block_len 64, CHUNK_START|CHUNK_END|ROOT|KEYED_HASH
#pragma unroll
    for (int r = 0; r < 7; ++r) {
        g(v[0], v[4], v[8], v[12], m[0], m[1]);
        g(v[1], v[5], v[9], v[13], m[2], m[3]);
        g(v[2], v[6], v[10], v[14], m[4], m[5]);
        g(v[3], v[7], v[11], v[15], m[6], m[7]);
        g(v[0], v[5], v[10], v[15], m[8], m[9]);
        g(v[1], v[6], v[11], v[12], m[10], m[11]);
        g(v[2], v[7], v[8], v[13], m[12], m[13]);
        g(v[3], v[4], v[9], v[14], m[14], m[15]);
        if (r < 6) {
            uint32_t t[16];
#pragma unroll
            for (int i = 0; i < 16; ++i) t[i] = m[perm[i]];
#pragma unroll
            for (int i = 0; i < 16; ++i) m[i] = t[i];
        }
    }
#pragma unroll
    for (int i = 0; i < 8; ++i) out[i] = v[i] ^ v[i + 8];
}

// ---------------------------------------------------------------------------
// Noise: X[r][l] = base[r][l] + F[r][p[l][0]] - F[r][p[l][1]]
// ---------------------------------------------------------------------------
__global__ void addNoise(const int8_t* __restrict__ base, const int8_t* __restrict__ factors,
                         const uint2* __restrict__ perm, int8_t* __restrict__ out, uint32_t k, uint32_t rank) {
    extern __shared__ int8_t f[];
    const size_t row = blockIdx.x;
    for (uint32_t i = threadIdx.x; i < rank; i += blockDim.x) f[i] = factors[row * rank + i];
    __syncthreads();
    const int8_t* src = base + row * k;
    int8_t* dst = out + row * k;
    for (uint32_t l = threadIdx.x * 4; l < k; l += blockDim.x * 4) {
        char4 b = *reinterpret_cast<const char4*>(src + l);
        uint2 p0 = perm[l], p1 = perm[l + 1], p2 = perm[l + 2], p3 = perm[l + 3];
        char4 o;
        o.x = int8_t(b.x + f[p0.x] - f[p0.y]);
        o.y = int8_t(b.y + f[p1.x] - f[p1.y]);
        o.z = int8_t(b.z + f[p2.x] - f[p2.y]);
        o.w = int8_t(b.w + f[p3.x] - f[p3.y]);
        *reinterpret_cast<char4*>(dst + l) = o;
    }
}

// ---------------------------------------------------------------------------
// GEMM + jackpot (CUTLASS mainloop, see pearl_mma_multistage.h)
// ---------------------------------------------------------------------------
using TBShape = cutlass::gemm::GemmShape<BM, BN, BK>;
using WarpShape = cutlass::gemm::GemmShape<WM, WN, BK>;
using DefaultMma = cutlass::gemm::threadblock::DefaultMma<
    int8_t, cutlass::layout::RowMajor, 16, int8_t, cutlass::layout::ColumnMajor, 16, int32_t, cutlass::layout::RowMajor,
    cutlass::arch::OpClassTensorOp, cutlass::arch::Sm80, TBShape, WarpShape, cutlass::gemm::GemmShape<16, 8, 32>, STAGES,
    cutlass::arch::OpMultiplyAddSaturate>;  // saturation never triggers: |sums| < 127 * 127 * 2^16 < 2^31
using MmaCore = typename DefaultMma::MmaCore;
using Mma = cutlass::gemm::threadblock::PearlMmaMultistage<
    typename MmaCore::Shape, typename DefaultMma::IteratorA, typename MmaCore::SmemIteratorA, MmaCore::kCacheOpA,
    typename DefaultMma::IteratorB, typename MmaCore::SmemIteratorB, MmaCore::kCacheOpB, int32_t,
    cutlass::layout::RowMajor, typename MmaCore::MmaPolicy, STAGES>;
constexpr int kWarpsM = BM / WM, kWarpsN = BN / WN, kThreads = 32 * kWarpsM * kWarpsN;
static_assert(Mma::FragmentC::kElements == 128, "one thread must own one 8 x 16 tile");
constexpr int kSmem = int(sizeof(typename Mma::SharedStorage)) + kThreads * 16 * 4;

struct SearchParams {
    const int8_t* A;   // noised, m x k
    const int8_t* Bt;  // noised, n x k
    uint32_t k;
    uint32_t rowBase;  // first row of this slice
    uint32_t blocksM, blocksN;
    uint32_t group;     // row-blocks walked per column-block (L2 reuse of A)
    uint32_t key[8];    // jackpot key (A noise seed)
    uint32_t bound[8];  // little-endian 256-bit bound
    uint32_t* hitCount;
    Hit* hits;
};

__global__ void __launch_bounds__(kThreads, 1) pearlGemm(const SearchParams p) {
#if defined(__CUDA_ARCH__) && __CUDA_ARCH__ < 800
    __trap();  // cp.async and m16n8k32 int8 MMA need Ampere or newer; create() refuses older GPUs
#else
    extern __shared__ __align__(16) uint8_t smem[];
    auto& storage = *reinterpret_cast<typename Mma::SharedStorage*>(smem);
    uint32_t* jackS = reinterpret_cast<uint32_t*>(smem + sizeof(typename Mma::SharedStorage));

    // Grouped launch order: consecutive blocks walk `group` row-blocks before
    // moving to the next column-block. With the whole slice as one group, A's
    // slice stays in L2 and B is streamed from DRAM once per slice.
    const uint32_t GROUP = p.group;
    const uint32_t pid = blockIdx.x, perGroup = GROUP * p.blocksN;
    const uint32_t firstM = (pid / perGroup) * GROUP;
    const uint32_t groupSize = min(p.blocksM - firstM, GROUP);
    const uint32_t rowBlock = p.rowBase + (firstM + (pid % perGroup) % groupSize) * BM;
    const uint32_t colBlock = ((pid % perGroup) / groupSize) * BN;
    const int k = int(p.k);

    typename Mma::IteratorA itA(typename Mma::IteratorA::Params(cutlass::layout::RowMajor(k)),
                                const_cast<int8_t*>(p.A + size_t(rowBlock) * k), {BM, k}, threadIdx.x, {0, 0});
    typename Mma::IteratorB itB(typename Mma::IteratorB::Params(cutlass::layout::ColumnMajor(k)),
                                const_cast<int8_t*>(p.Bt + size_t(colBlock) * k), {k, BN}, threadIdx.x, {0, 0});
    const int warp = __shfl_sync(0xffffffffu, int(threadIdx.x) / 32, 0);
    const uint32_t lane = threadIdx.x % 32;
    Mma mma(storage, threadIdx.x, warp, lane);
    typename Mma::FragmentC accum;

#pragma unroll
    for (int i = 0; i < 16; ++i) jackS[i * kThreads + threadIdx.x] = 0;
    int chunk = 0;
    auto fold = [&](uint32_t x) {
        uint32_t* w = &jackS[(chunk & 15) * kThreads + threadIdx.x];
        *w = __funnelshift_l(*w, *w, 13) ^ x;
        ++chunk;
    };
    // rank 128 = two 64-wide mainloop iterations per jackpot chunk
    mma.template run_with_chunk_xor_after<2>(k / BK, accum, itA, itB, fold);

    uint32_t jack[16];
#pragma unroll
    for (int i = 0; i < 16; ++i) jack[i] = jackS[i * kThreads + threadIdx.x];
    uint32_t h[8];
    blake3Keyed64(p.key, jack, h);
    bool ok = true;
#pragma unroll
    for (int i = 7; i >= 0; --i) {
        if (h[i] != p.bound[i]) {
            ok = h[i] < p.bound[i];
            break;
        }
    }
    if (ok) {
        uint32_t idx = atomicAdd(p.hitCount, 1u);
        if (idx < kMaxHits) {
            // CUTLASS numbers warps column-major within the threadblock.
            p.hits[idx].row = rowBlock + (warp % kWarpsM) * WM + (lane >> 2);
            p.hits[idx].col = colBlock + (warp / kWarpsM) * WN + 2 * (lane & 3);
        }
    }
#endif
}

class CudaPearlSearcher : public PearlSearcher {
public:
    ~CudaPearlSearcher() override {
        cudaSetDevice(ordinal_);
        if (compute_) cudaStreamSynchronize(compute_);
        if (copy_) cudaStreamSynchronize(copy_);
        for (auto& s : slots_) {
            for (void* ptr : {(void*)s.dA, (void*)s.dAn, (void*)s.dAL, (void*)s.dAP}) cudaFree(ptr);
            for (void* ptr : {(void*)s.host.a, (void*)s.host.aL, (void*)s.host.aPerm}) cudaFreeHost(ptr);
            if (s.ready) cudaEventDestroy(s.ready);
        }
        for (auto& q : results_) {
            for (void* ptr : {(void*)q.dCount, (void*)q.dHits}) cudaFree(ptr);
            for (void* ptr : {(void*)q.hCount, (void*)q.hHits}) cudaFreeHost(ptr);
            if (q.done) cudaEventDestroy(q.done);
        }
        for (void* ptr : {(void*)dB_, (void*)dBn_, (void*)dBR_, (void*)dBP_}) cudaFree(ptr);
        if (compute_) cudaStreamDestroy(compute_);
        if (copy_) cudaStreamDestroy(copy_);
    }

    bool init(int ordinal, uint32_t m, uint32_t n, uint32_t k, uint32_t rank, int slots, int queueDepth,
              std::string& err) {
        ordinal_ = ordinal;
        m_ = m;
        n_ = n;
        k_ = k;
        rank_ = rank;
        if (m % BM || n % BN || k % BK || rank != 2 * BK || (k / rank) % 16) {
            err = "unsupported Pearl dimensions";
            return false;
        }
        cudaDeviceProp prop{};
        if (cudaGetDeviceProperties(&prop, ordinal) == cudaSuccess && prop.major < 8) {
            err = "Pearl mining needs an Ampere (RTX 30) or newer GPU";
            return false;
        }
        if (!ok(cudaSetDevice(ordinal), err)) return false;
        // Sleep in stream syncs instead of spinning a CPU core through every search.
        if (cudaSetDeviceFlags(cudaDeviceScheduleBlockingSync) != cudaSuccess) cudaGetLastError();
        if (!ok(cudaFuncSetAttribute(pearlGemm, cudaFuncAttributeMaxDynamicSharedMemorySize, kSmem), err) ||
            !ok(cudaStreamCreateWithFlags(&compute_, cudaStreamNonBlocking), err) ||
            !ok(cudaStreamCreateWithFlags(&copy_, cudaStreamNonBlocking), err) ||
            !ok(cudaMalloc(&dB_, size_t(n) * k), err) || !ok(cudaMalloc(&dBn_, size_t(n) * k), err) ||
            !ok(cudaMalloc(&dBR_, size_t(n) * rank), err) || !ok(cudaMalloc(&dBP_, size_t(k) * 8), err))
            return false;
        slots_.resize(size_t(std::max(2, slots)));
        for (auto& s : slots_) {
            if (!ok(cudaMalloc(&s.dA, size_t(m) * k), err) || !ok(cudaMalloc(&s.dAn, size_t(m) * k), err) ||
                !ok(cudaMalloc(&s.dAL, size_t(m) * rank), err) || !ok(cudaMalloc(&s.dAP, size_t(k) * 8), err) ||
                !ok(cudaMallocHost(&s.host.a, size_t(m) * k), err) ||
                !ok(cudaMallocHost(&s.host.aL, size_t(m) * rank), err) ||
                !ok(cudaMallocHost(&s.host.aPerm, size_t(k) * 8), err) ||
                !ok(cudaEventCreateWithFlags(&s.ready, cudaEventDisableTiming), err))
                return false;
        }
        // One result buffer per queued search; waiting on its event sleeps instead of spinning.
        results_.resize(size_t(std::max(1, queueDepth)));
        for (auto& q : results_) {
            if (!ok(cudaMalloc(&q.dCount, 4), err) || !ok(cudaMalloc(&q.dHits, sizeof(Hit) * kMaxHits), err) ||
                !ok(cudaMallocHost(&q.hCount, 4), err) || !ok(cudaMallocHost(&q.hHits, sizeof(Hit) * kMaxHits), err) ||
                !ok(cudaEventCreateWithFlags(&q.done, cudaEventDisableTiming | cudaEventBlockingSync), err))
                return false;
        }
        return true;
    }

    bool setB(const int8_t* bt, const int8_t* bR, const uint32_t* bPerm, std::string& err) override {
        cudaSetDevice(ordinal_);
        if (queued_ > 0) {
            err = "B changed while searches were queued";
            return false;
        }
        if (!ok(cudaStreamSynchronize(compute_), err) ||
            !ok(cudaMemcpyAsync(dB_, bt, size_t(n_) * k_, cudaMemcpyHostToDevice, compute_), err) ||
            !ok(cudaMemcpyAsync(dBR_, bR, size_t(n_) * rank_, cudaMemcpyHostToDevice, compute_), err) ||
            !ok(cudaMemcpyAsync(dBP_, bPerm, size_t(k_) * 8, cudaMemcpyHostToDevice, compute_), err))
            return false;
        addNoise<<<n_, 256, rank_, compute_>>>(dB_, dBR_, reinterpret_cast<const uint2*>(dBP_), dBn_, k_, rank_);
        return ok(cudaGetLastError(), err) && ok(cudaStreamSynchronize(compute_), err);
    }

    PearlHostSlot hostSlot(int slot) override { return slots_[size_t(slot) % slots_.size()].host; }

    bool stage(int slot, size_t aBytes, std::string& err) override {
        cudaSetDevice(ordinal_);
        Slot& s = slots_[size_t(slot) % slots_.size()];
        aBytes = std::min(aBytes, size_t(m_) * k_);
        if (!ok(cudaMemcpyAsync(s.dA, s.host.a, aBytes, cudaMemcpyHostToDevice, copy_), err) ||
            !ok(cudaMemcpyAsync(s.dAL, s.host.aL, size_t(m_) * rank_, cudaMemcpyHostToDevice, copy_), err) ||
            !ok(cudaMemcpyAsync(s.dAP, s.host.aPerm, size_t(k_) * 8, cudaMemcpyHostToDevice, copy_), err))
            return false;
        addNoise<<<m_, 256, rank_, copy_>>>(s.dA, s.dAL, reinterpret_cast<const uint2*>(s.dAP), s.dAn, k_, rank_);
        return ok(cudaGetLastError(), err) && ok(cudaEventRecord(s.ready, copy_), err);
    }

    bool launch(int slot, uint32_t rowBegin, uint32_t rows, const uint8_t aSeed[32], const uint8_t boundLE[32],
                std::string& err) override {
        cudaSetDevice(ordinal_);
        if (queued_ == results_.size()) {
            err = "Pearl search queue is full";
            return false;
        }
        Slot& s = slots_[size_t(slot) % slots_.size()];
        Result& q = results_[(head_ + queued_) % results_.size()];
        SearchParams p{};
        p.A = s.dAn;
        p.Bt = dBn_;
        p.k = k_;
        p.rowBase = rowBegin;
        p.blocksM = rows / BM;
        p.blocksN = n_ / BN;
        p.group = p.blocksM;  // the whole slice: its A rows (8192 x 4096 = 32 MB) stay in L2
        std::memcpy(p.key, aSeed, 32);
        std::memcpy(p.bound, boundLE, 32);
        p.hitCount = q.dCount;
        p.hits = q.dHits;
        if (!ok(cudaStreamWaitEvent(compute_, s.ready, 0), err)) return false;
        cudaMemsetAsync(q.dCount, 0, 4, compute_);
        pearlGemm<<<p.blocksM * p.blocksN, kThreads, kSmem, compute_>>>(p);
        cudaMemcpyAsync(q.hCount, q.dCount, 4, cudaMemcpyDeviceToHost, compute_);
        cudaMemcpyAsync(q.hHits, q.dHits, sizeof(Hit) * kMaxHits, cudaMemcpyDeviceToHost, compute_);
        if (!ok(cudaGetLastError(), err) || !ok(cudaEventRecord(q.done, compute_), err)) return false;
        ++queued_;
        return true;
    }

    bool collect(std::vector<std::pair<uint32_t, uint32_t>>& hits, std::string& err) override {
        cudaSetDevice(ordinal_);
        hits.clear();
        if (queued_ == 0) {
            err = "no Pearl search queued";
            return false;
        }
        Result& q = results_[head_];
        head_ = (head_ + 1) % results_.size();
        --queued_;
        if (!ok(cudaEventSynchronize(q.done), err)) return false;
        for (uint32_t i = 0; i < *q.hCount && i < uint32_t(kMaxHits); ++i) hits.emplace_back(q.hHits[i].row, q.hHits[i].col);
        return true;
    }

private:
    struct Slot {
        PearlHostSlot host;
        int8_t *dA = nullptr, *dAn = nullptr, *dAL = nullptr;
        uint32_t* dAP = nullptr;
        cudaEvent_t ready = nullptr;
    };
    struct Result {
        uint32_t *dCount = nullptr, *hCount = nullptr;
        Hit *dHits = nullptr, *hHits = nullptr;
        cudaEvent_t done = nullptr;
    };
    int ordinal_ = 0;
    uint32_t m_ = 0, n_ = 0, k_ = 0, rank_ = 0;
    cudaStream_t compute_ = nullptr, copy_ = nullptr;
    int8_t *dB_ = nullptr, *dBn_ = nullptr, *dBR_ = nullptr;
    uint32_t* dBP_ = nullptr;
    std::vector<Slot> slots_;
    std::vector<Result> results_;  // ring: queued_ searches starting at head_
    size_t head_ = 0, queued_ = 0;

    static bool ok(cudaError_t rc, std::string& err) {
        if (rc == cudaSuccess) return true;
        err = cudaGetErrorString(rc);
        return false;
    }
};

}  // namespace

std::unique_ptr<PearlSearcher> PearlSearcher::create(int ordinal, uint32_t m, uint32_t n, uint32_t k, uint32_t rank,
                                                     int slots, int queueDepth, std::string& err) {
    auto s = std::make_unique<CudaPearlSearcher>();
    if (!s->init(ordinal, m, n, k, rank, slots, queueDepth, err)) return nullptr;
    return s;
}

}  // namespace brs::cuda
