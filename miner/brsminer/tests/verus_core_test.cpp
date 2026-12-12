// Checks the portable VerusHash finalisation used by the CUDA kernel
// (src/gpu/cuda/VerusCore.h) against the SSE implementation, on the CPU.
//   g++ -O2 -std=c++17 -maes -mpclmul -msse4.1 -mavx -Isrc -Ithird_party tests/verus_core_test.cpp \
//       src/hash/VerusHash.cpp third_party/verus/haraka.c third_party/verus/verus_clhash.cpp
#include <x86intrin.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "gpu/cuda/VerusCore.h"
#include "hash/VerusHash.h"

using namespace brs;
using verus_core::V128;

namespace {

// Key with copy-on-write over the job's key, like the GPU's (here a plain copy).
struct PlainKey {
    V128 e[verus_core::kKeyEntries];
    V128 load(int i) const { return e[i]; }
    void store(int i, V128 v) { e[i] = v; }
};

bool checkPrimitives(std::mt19937_64& rng, const uint32_t* t) {
    long bad = 0;
    for (int n = 0; n < 2000000; ++n) {
        const uint64_t a = rng(), b = rng(), c = rng(), d = rng();
        __m128i x = _mm_set_epi64x(int64_t(b), int64_t(a)), y = _mm_set_epi64x(int64_t(d), int64_t(c)), r;
        V128 vx{a, b}, vy{c, d}, vr;
        r = _mm_clmulepi64_si128(x, x, 0x10);
        vr = verus_core::clmulLoHi(vx);
        bad += std::memcmp(&r, &vr, 16) != 0;
        r = _mm_mulhrs_epi16(x, y);
        vr = verus_core::mulhrs(vx, vy);
        bad += std::memcmp(&r, &vr, 16) != 0;
        r = _mm_aesenc_si128(x, y);
        vr = verus_core::aesenc(vx, vy, t);
        bad += std::memcmp(&r, &vr, 16) != 0;
    }
    std::printf("primitives (clmul, mulhrs, aesenc, 2M each): %ld mismatches\n", bad);
    return bad == 0;
}

}  // namespace

int main() {
    std::vector<uint32_t> t(1024);
    verus_core::buildAesTables(t.data());
    std::mt19937_64 rng(2024);
    bool ok = checkPrimitives(rng, t.data());

    for (int v23 = 0; v23 < 2; ++v23) {
        long bad = 0, total = 0;
        for (int job = 0; job < 40; ++job) {
            // Random 1487-byte data: tail 15, as a Verus header + solution.
            std::vector<uint8_t> data(1487);
            for (auto& x : data) x = uint8_t(rng());
            verus::Hasher h;
            h.setVersion23(v23);
            if (!h.prepare(data.data(), data.size()) || h.tailLength() != 15) return 2;
            uint8_t st[64];
            h.exportState(st);
            PlainKey base;
            std::memcpy(base.e, h.key(), sizeof(base.e));
            for (uint32_t n = 0; n < 25000; ++n, ++total) {
                const uint32_t nonce = uint32_t(rng());
                uint8_t want[32];
                h.mine(11, nonce, want);
                V128 s[4];
                std::memcpy(s, st, 64);
                std::memcpy(reinterpret_cast<uint8_t*>(s) + 32 + 11, &nonce, 4);
                for (int simt = 0; simt < 2; ++simt) {
                    PlainKey k = base;
                    uint64_t got[4];
                    if (v23) simt ? verus_core::finish<true, true>(k, s, 15, t.data(), got)
                                  : verus_core::finish<true, false>(k, s, 15, t.data(), got);
                    else simt ? verus_core::finish<false, true>(k, s, 15, t.data(), got)
                              : verus_core::finish<false, false>(k, s, 15, t.data(), got);
                    if (std::memcmp(got, want, 32) != 0 && bad++ < 3)
                        std::printf("  mismatch (%s) job %d nonce %08x\n", simt ? "simt" : "reference", job, nonce);
                }
            }
        }
        std::printf("VerusHash 2.%d portable (reference + SIMT shapes) vs SSE: %ld hashes, %ld mismatches\n", v23 ? 3 : 2, total, bad);
        ok = ok && bad == 0;
    }
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
