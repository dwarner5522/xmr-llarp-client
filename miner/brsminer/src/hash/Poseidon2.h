#pragma once

// Poseidon2 over the Goldilocks field (p = 2^64 - 2^32 + 1), width 12, rate 8,
// 8 external + 22 internal rounds, matching qp-poseidon-core 3.1.0 (Quantus
// QPoW). Usable from both host C++ and CUDA device code.

#include <cstdint>

#if defined(__CUDACC__)
#define BRS_HD __host__ __device__ __forceinline__
#define BRS_UNROLL _Pragma("unroll")
#else
#define BRS_HD inline
#define BRS_UNROLL
#endif

namespace brs::poseidon2 {

constexpr uint64_t P = 0xFFFFFFFF00000001ULL;
constexpr uint64_t EPS = 0xFFFFFFFFULL;  // 2^64 - P
constexpr int WIDTH = 12;
constexpr int RATE = 8;

using u128 = unsigned __int128;

BRS_HD uint64_t mulhi(uint64_t a, uint64_t b) {
#if defined(__CUDA_ARCH__)
    return __umul64hi(a, b);
#else
    return uint64_t((unsigned __int128)a * b >> 64);
#endif
}

// Device code uses PTX carry flags instead of 64-bit compare + select pairs:
// after sub.cc, `subc.u32 m, 0, 0` is 0xFFFFFFFF (== EPS) on borrow; after
// add.cc, `addc.u32 m, 0, 0` + `neg` gives the same mask on carry. Host code
// uses the equivalent portable forms.

// a + b mod p; inputs may be non-canonical (< 2^64), output < 2^64.
BRS_HD uint64_t add(uint64_t a, uint64_t b) {
#if defined(__CUDA_ARCH__)
    uint64_t r;
    asm("{\n\t.reg .u32 m;\n\t.reg .u64 mm;\n\t"
        "add.cc.u64 %0, %1, %2;\n\t"
        "addc.u32 m, 0, 0;\n\t"
        "neg.s32 m, m;\n\t"
        "cvt.u64.u32 mm, m;\n\t"
        "add.cc.u64 %0, %0, mm;\n\t"
        "addc.u32 m, 0, 0;\n\t"
        "neg.s32 m, m;\n\t"
        "cvt.u64.u32 mm, m;\n\t"
        "add.u64 %0, %0, mm;\n\t}"
        : "=l"(r) : "l"(a), "l"(b));
    return r;
#else
    uint64_t s = a + b;
    uint64_t carry = s < a;
    uint64_t t = s + carry * EPS;
    // A second wrap is only possible when s >= 2^64 - EPS, so one more fix-up suffices.
    return t + (t < s) * EPS;
#endif
}

// a + c for c < P: a single fix-up suffices.
BRS_HD uint64_t addConst(uint64_t a, uint64_t c) {
#if defined(__CUDA_ARCH__)
    uint64_t r;
    asm("{\n\t.reg .u32 m;\n\t.reg .u64 mm;\n\t"
        "add.cc.u64 %0, %1, %2;\n\t"
        "addc.u32 m, 0, 0;\n\t"
        "neg.s32 m, m;\n\t"
        "cvt.u64.u32 mm, m;\n\t"
        "add.u64 %0, %0, mm;\n\t}"
        : "=l"(r) : "l"(a), "l"(c));
    return r;
#else
    uint64_t r = a + c;
    return r < c ? r + EPS : r;
#endif
}

// Reduces hi * 2^64 + lo modulo p (output < 2^64, possibly non-canonical).
// Uses 2^64 == EPS and 2^96 == -1 (mod p): x == lo - hi[63:32] + hi[31:0] * EPS.
BRS_HD uint64_t reduce128(uint64_t lo, uint64_t hi) {
#if defined(__CUDA_ARCH__)
    uint64_t r;
    asm("{\n\t.reg .u32 h0, h1, m;\n\t.reg .u64 t, u, mm, w;\n\t"
        "mov.b64 {h0, h1}, %2;\n\t"
        "cvt.u64.u32 w, h1;\n\t"
        "sub.cc.u64 t, %1, w;\n\t"
        "subc.u32 m, 0, 0;\n\t"
        "cvt.u64.u32 mm, m;\n\t"
        "sub.u64 t, t, mm;\n\t"
        "cvt.u64.u32 w, h0;\n\t"
        "mov.b64 u, {0, h0};\n\t"
        "sub.u64 u, u, w;\n\t"
        "add.cc.u64 %0, t, u;\n\t"
        "addc.u32 m, 0, 0;\n\t"
        "neg.s32 m, m;\n\t"
        "cvt.u64.u32 mm, m;\n\t"
        "add.u64 %0, %0, mm;\n\t}"
        : "=l"(r) : "l"(lo), "l"(hi));
    return r;
#else
    uint64_t hiHi = hi >> 32;
    uint64_t hiLo = hi & EPS;
    uint64_t t0 = lo - hiHi;
    if (lo < hiHi) t0 -= EPS;  // borrow
    uint64_t t1 = hiLo * EPS;
    uint64_t r = t0 + t1;
    if (r < t1) r += EPS;      // carry
    return r;
#endif
}

BRS_HD uint64_t mul(uint64_t a, uint64_t b) { return reduce128(a * b, mulhi(a, b)); }

// a * b + c reduced once.
BRS_HD uint64_t mulAdd(uint64_t a, uint64_t b, uint64_t c) {
    uint64_t lo = a * b;
    uint64_t hi = mulhi(a, b);
#if defined(__CUDA_ARCH__)
    asm("add.cc.u64 %0, %0, %2;\n\taddc.u64 %1, %1, 0;" : "+l"(lo), "+l"(hi) : "l"(c));
#else
    lo += c;
    hi += lo < c;
#endif
    return reduce128(lo, hi);
}

BRS_HD uint64_t canonical(uint64_t a) { return a >= P ? a - P : a; }

BRS_HD uint64_t exp7(uint64_t x) {
    uint64_t x2 = mul(x, x);
    uint64_t x3 = mul(x2, x);
    uint64_t x4 = mul(x2, x2);
    return mul(x3, x4);
}

#define BRS_P2_INTERNAL                                                                                     \
    {0x97f7798a784ad863ULL, 0xd1d2bf082f60d4f0ULL, 0x69a377a79f9ad206ULL, 0xa9d06906a3858e24ULL,              \
     0x295275001eede5b5ULL, 0x5874e441117bd746ULL, 0x8a084bbba8ed86ccULL, 0x3defd7645cde6425ULL,              \
     0x3998cfe6871cc137ULL, 0x3e52ef8bca48314aULL, 0x964a209f85dc9eccULL, 0x3fcc9ee82cc4577eULL,              \
     0x8e79b4a5d0096d6dULL, 0x8492362ad2392556ULL, 0xee72f470262574d6ULL, 0x1e0e18496da2444aULL,              \
     0x0f3a74bf215eaac6ULL, 0x1b061b76a1c0ded3ULL, 0x192c42d86803d7a6ULL, 0xf6d49ff997ae0260ULL,              \
     0x3ec372e7a0fa3786ULL, 0x5538cdf4f23445d3ULL}

#define BRS_P2_DIAG                                                                                         \
    {0xc3b6c08e23ba9300ULL, 0xd84b5de94a324fb6ULL, 0x0d0c371c5b35b84fULL, 0x7964f570e7188037ULL,              \
     0x5daf18bbd996604bULL, 0x6743bc47b9595257ULL, 0x5528b9362c59bb70ULL, 0xac45e25b7127b68bULL,              \
     0xa2077d7dfbb606b5ULL, 0xf3faac6faee378aeULL, 0x0c6388b51545e883ULL, 0xd27dbb6944917b60ULL}

#define BRS_P2_EXTERNAL                                                                                     \
    {/* initial */                                                                                          \
     {0xc002e770975b1607ULL, 0xbca51a8dfe14593aULL, 0x72938dfbe774f7f9ULL, 0xe4f2fe29e03234acULL,             \
      0xd5e0ba2f541b6449ULL, 0xec33b868f3cc46c1ULL, 0x486dcb55419d475aULL, 0x6c1cb2a358cc24f1ULL,             \
      0xe3f30d509a1436bbULL, 0xd9a64f068dca7c29ULL, 0xe59b3f57aabba1aeULL, 0x2a3dd4505b478fdcULL},            \
     {0xada1f8dc7676ed25ULL, 0x2711aa8b5509d516ULL, 0x4ae6acd0c9c92897ULL, 0x56eb3d6b5256d67aULL,             \
      0x1f7a9d55923bf51eULL, 0x3600427d397a7f68ULL, 0xe5076df75b72c3d0ULL, 0xfcd59aa12c6090adULL,             \
      0xcd895e8c68b57a9eULL, 0x41df7ef9d730ae3eULL, 0xee3e2b889abe977dULL, 0xd29bb7edbeb9c405ULL},            \
     {0x7d5c08eef608e382ULL, 0x89ae889caaf0802cULL, 0xb35a8e976d2af617ULL, 0xdb14234eafaf5173ULL,             \
      0x78f04462d48b1c98ULL, 0x265293b0e47ce88aULL, 0x999a649b69b9d32fULL, 0x64b0a186698e01d3ULL,             \
      0xee0b22d0dfae8bb8ULL, 0x4fd53e50ca04a7eeULL, 0x5762bfe181f25047ULL, 0xf51593e2beb5e3bdULL},            \
     {0x1e5e2b5760e32477ULL, 0x622462a1f9aaaeedULL, 0xaa284b3ecdb222aeULL, 0x63c8e72f542bf3fcULL,             \
      0x3ba588cacb43b5e0ULL, 0x23eda6f3c99150ddULL, 0xaad3bea4baac9a5aULL, 0xe9da8d699b94184aULL,             \
      0xcdb13f4cd93e024cULL, 0x902cbd0956f655e3ULL, 0x5b4e40ffc759532fULL, 0xde795c20a2357af7ULL},            \
     /* terminal */                                                                                         \
     {0x7b72c539e0ea4c6eULL, 0x144573dae2ce9976ULL, 0x802028b68f35fc88ULL, 0x6d36c5022c4fe7c2ULL,             \
      0xa205d0ffa9b9def3ULL, 0xf6e7e38b1ea6ba2fULL, 0x34f7909ae5258d64ULL, 0xb0464d9d77b97fcaULL,             \
      0x64ddb9d5de7e00a6ULL, 0x0ed0d75c27975d97ULL, 0x1cbb36f11127338bULL, 0x6673e505cfd0b6baULL},            \
     {0x605f902830872e01ULL, 0x3fd5eb927e95fe4fULL, 0xe81025b5a24c69cdULL, 0xf7d0ce75de23f74eULL,             \
      0xf39942b6a8585089ULL, 0x6d808a08f7b71df6ULL, 0xf8806b6588f49a8bULL, 0x57df2d8c2a32107aULL,             \
      0x16e7c2074d654a2dULL, 0x213de241fcf33835ULL, 0xb0f2b8905a0976f6ULL, 0xd8e3cf2bbd355417ULL},            \
     {0xe498691679d9330fULL, 0x763b45d2a3821b28ULL, 0x0908bf65eb0a1f0dULL, 0x7691eb2d194b24f4ULL,             \
      0x0e43551233ae13b2ULL, 0x93c393dbfc2fe76fULL, 0x98f607485d48cdeaULL, 0xe3d95f30309819c0ULL,             \
      0x1ef581a93eaf6acfULL, 0x0b24c1b7a030fca4ULL, 0x624370be5670b327ULL, 0x5f1e28615a11e486ULL},            \
     {0xfe04051f909e042bULL, 0x7257e5b147fd3803ULL, 0xe6ae134bb82f2e78ULL, 0x5711fd5cf4784511ULL,             \
      0xf83a42660c08c0bcULL, 0x2cd8c96d9a3ce855ULL, 0x7d2ffb1bb0e17271ULL, 0x85ae1528caea3811ULL,             \
      0x52a345d5c7adb0b8ULL, 0x504c4c51f3faee94ULL, 0xbce34a649cfccaf9ULL, 0xe0a3389266fb6dc9ULL}}

// Reduces x with x >> 64 < 2^32 (sums of a few field elements): x == lo + hi * EPS.
BRS_HD uint64_t reduceSmall(u128 x) {
    uint64_t lo = uint64_t(x);
    uint64_t hi = uint64_t(x >> 64);
    uint64_t t = (hi << 32) - hi;
#if defined(__CUDA_ARCH__)
    uint64_t r;
    asm("{\n\t.reg .u32 m;\n\t.reg .u64 mm;\n\t"
        "add.cc.u64 %0, %1, %2;\n\t"
        "addc.u32 m, 0, 0;\n\t"
        "neg.s32 m, m;\n\t"
        "cvt.u64.u32 mm, m;\n\t"
        "add.u64 %0, %0, mm;\n\t}"
        : "=l"(r) : "l"(lo), "l"(t));
    return r;
#else
    uint64_t r = lo + t;
    return r < t ? r + EPS : r;
#endif
}

// External linear layer, evaluated lazily in 128 bits and reduced once per
// output: M4 = [[2,3,1,1],[1,2,3,1],[1,1,2,3],[3,1,1,2]] on each 4-chunk, then
// every element gets the sum of its column across the three chunks.
BRS_HD void externalLinear(uint64_t s[WIDTH]) {
    u128 y[WIDTH];
BRS_UNROLL
    for (int c = 0; c < WIDTH; c += 4) {
        u128 x0 = s[c], x1 = s[c + 1], x2 = s[c + 2], x3 = s[c + 3];
        u128 t01 = x0 + x1, t23 = x2 + x3, t0123 = t01 + t23;
        u128 t01123 = t0123 + x1, t01233 = t0123 + x3;
        y[c + 0] = t01123 + t01;       // 2x0 + 3x1 + x2 + x3
        y[c + 1] = t01123 + x2 + x2;   // x0 + 2x1 + 3x2 + x3
        y[c + 2] = t01233 + t23;       // x0 + x1 + 2x2 + 3x3
        y[c + 3] = t01233 + x0 + x0;   // 3x0 + x1 + x2 + 2x3
    }
BRS_UNROLL
    for (int k = 0; k < 4; ++k) {
        u128 col = y[k] + y[k + 4] + y[k + 8];
        s[k] = reduceSmall(y[k] + col);
        s[k + 4] = reduceSmall(y[k + 4] + col);
        s[k + 8] = reduceSmall(y[k + 8] + col);
    }
}

BRS_HD void permute(uint64_t s[WIDTH]) {
    constexpr uint64_t internalRc[22] = BRS_P2_INTERNAL;
    constexpr uint64_t diag[WIDTH] = BRS_P2_DIAG;
    constexpr uint64_t externalRc[8][WIDTH] = BRS_P2_EXTERNAL;

    externalLinear(s);
BRS_UNROLL
    for (int r = 0; r < 4; ++r) {
BRS_UNROLL
        for (int i = 0; i < WIDTH; ++i) s[i] = exp7(addConst(s[i], externalRc[r][i]));
        externalLinear(s);
    }
BRS_UNROLL
    for (int r = 0; r < 22; ++r) {
        s[0] = exp7(addConst(s[0], internalRc[r]));
        u128 acc = s[0];
BRS_UNROLL
        for (int i = 1; i < WIDTH; ++i) acc += s[i];
        const uint64_t sum = reduceSmall(acc);
        // state[i] = sum + state[i] * diag[i], reduced once.
BRS_UNROLL
        for (int i = 0; i < WIDTH; ++i) s[i] = mulAdd(s[i], diag[i], sum);
    }
BRS_UNROLL
    for (int r = 4; r < 8; ++r) {
BRS_UNROLL
        for (int i = 0; i < WIDTH; ++i) s[i] = exp7(addConst(s[i], externalRc[r][i]));
        externalLinear(s);
    }
}

// Absorbs 8 little-endian 32-bit words (one rate block) and permutes.
BRS_HD void absorbWords(uint64_t s[WIDTH], const uint32_t w[RATE]) {
BRS_UNROLL
    for (int i = 0; i < RATE; ++i) s[i] = add(s[i], uint64_t(w[i]));
    permute(s);
}

}  // namespace brs::poseidon2
