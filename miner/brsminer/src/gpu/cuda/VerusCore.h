#pragma once

// Portable VerusHash 2.2 / 2.3 finalisation (VerusCLHash + keyed Haraka512)
// for the CUDA kernel, written without x86 intrinsics. The same code compiles
// as plain C++ so it can be checked against the SSE implementation on the CPU
// (tests/verus_core_test.cpp).
//
// Each round mirrors VerusCoin's verusclhash_sv2_2_loop (src/crypto/verus_clhash.cpp,
// v1.3.0) step by step, with the key loads and stores in the same order, so the
// case where prand and prandex name the same key entry behaves identically.
//
// The emulated instructions:
//   carry-less multiply (PCLMULQDQ): 32x32 products with 4-bit "holes" so no
//     carry reaches a bit that is kept, combined with Karatsuba into 64x64.
//   AESENC: T-tables.
//   PMULHRSW, PUNPCKLDQ / PUNPCKHDQ, PSHUFB: per lane.

#include <stdint.h>

#ifdef __CUDACC__
#define VC_FN __host__ __device__ __forceinline__
#else
#define VC_FN static inline
#endif

namespace brs::verus_core {

struct V128 {
    uint64_t lo, hi;
};

constexpr int kKeyEntries = 552;     // VERUSKEYSIZE / 16
constexpr uint32_t kKeyMask = 511;   // (8192 - 1) >> 4: entries CLHash indexes directly
constexpr int kMaxMutations = 64;    // two key entries are written per round, 32 rounds

VC_FN V128 vx(V128 a, V128 b) { return V128{a.lo ^ b.lo, a.hi ^ b.hi}; }
VC_FN uint32_t dw(const V128& a, int i) {
    return uint32_t(i < 2 ? a.lo >> (32 * i) : a.hi >> (32 * (i - 2)));
}
VC_FN V128 fromDw(uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3) {
    return V128{uint64_t(d0) | uint64_t(d1) << 32, uint64_t(d2) | uint64_t(d3) << 32};
}

// Carry-less 32x32 -> 64. Each partial product x_i * y_j has at most 8 terms per
// kept bit position (< 16), so its 4-bit groups never carry into each other.
VC_FN uint64_t bmul32(uint32_t x, uint32_t y) {
    const uint32_t x0 = x & 0x11111111u, x1 = x & 0x22222222u, x2 = x & 0x44444444u, x3 = x & 0x88888888u;
    const uint32_t y0 = y & 0x11111111u, y1 = y & 0x22222222u, y2 = y & 0x44444444u, y3 = y & 0x88888888u;
    const uint64_t z0 = (uint64_t(x0) * y0) ^ (uint64_t(x1) * y3) ^ (uint64_t(x2) * y2) ^ (uint64_t(x3) * y1);
    const uint64_t z1 = (uint64_t(x0) * y1) ^ (uint64_t(x1) * y0) ^ (uint64_t(x2) * y3) ^ (uint64_t(x3) * y2);
    const uint64_t z2 = (uint64_t(x0) * y2) ^ (uint64_t(x1) * y1) ^ (uint64_t(x2) * y0) ^ (uint64_t(x3) * y3);
    const uint64_t z3 = (uint64_t(x0) * y3) ^ (uint64_t(x1) * y2) ^ (uint64_t(x2) * y1) ^ (uint64_t(x3) * y0);
    return (z0 & 0x1111111111111111ull) | (z1 & 0x2222222222222222ull) | (z2 & 0x4444444444444444ull) |
           (z3 & 0x8888888888888888ull);
}

// Carry-less 64x64 -> 128 (Karatsuba over bmul32).
VC_FN V128 clmul64(uint64_t a, uint64_t b) {
    const uint32_t a0 = uint32_t(a), a1 = uint32_t(a >> 32), b0 = uint32_t(b), b1 = uint32_t(b >> 32);
    const uint64_t lo = bmul32(a0, b0), hi = bmul32(a1, b1);
    const uint64_t mid = bmul32(a0 ^ a1, b0 ^ b1) ^ lo ^ hi;
    return V128{lo ^ (mid << 32), hi ^ (mid >> 32)};
}

// _mm_clmulepi64_si128(x, x, 0x10): low qword times high qword.
VC_FN V128 clmulLoHi(V128 x) { return clmul64(x.lo, x.hi); }

// _mm_mulhrs_epi16
VC_FN uint32_t mulhrs2(uint32_t a, uint32_t b) {
    const int32_t lo = (int32_t(int16_t(a)) * int32_t(int16_t(b)) + 0x4000) >> 15;
    const int32_t hi = (int32_t(int16_t(a >> 16)) * int32_t(int16_t(b >> 16)) + 0x4000) >> 15;
    return (uint32_t(lo) & 0xFFFFu) | (uint32_t(hi) << 16);
}
VC_FN V128 mulhrs(V128 a, V128 b) {
    return fromDw(mulhrs2(dw(a, 0), dw(b, 0)), mulhrs2(dw(a, 1), dw(b, 1)), mulhrs2(dw(a, 2), dw(b, 2)),
                  mulhrs2(dw(a, 3), dw(b, 3)));
}

// _mm_cvtsi32_si128(int64 % int32): the low 32 bits of the remainder, rest zero.
VC_FN V128 modulo(int64_t dividend, uint64_t selector) {
    const int32_t divisor = int32_t(uint32_t(selector));  // never zero in the cases that use it
    return V128{uint64_t(uint32_t(int32_t(dividend % int64_t(divisor)))), 0};
}

// _mm_aesenc_si128 with 4 T-tables (t[0..255] = T0, t[256..] = T1, ...).
VC_FN V128 aesenc(V128 s, V128 k, const uint32_t* t) {
    const uint32_t c0 = dw(s, 0), c1 = dw(s, 1), c2 = dw(s, 2), c3 = dw(s, 3);
#define VC_COL(a, b, c, d) \
    (t[(a) & 0xFF] ^ t[256 + (((b) >> 8) & 0xFF)] ^ t[512 + (((c) >> 16) & 0xFF)] ^ t[768 + ((d) >> 24)])
    const uint32_t r0 = VC_COL(c0, c1, c2, c3), r1 = VC_COL(c1, c2, c3, c0), r2 = VC_COL(c2, c3, c0, c1),
                   r3 = VC_COL(c3, c0, c1, c2);
#undef VC_COL
    return vx(fromDw(r0, r1, r2, r3), k);
}

// MIX2 (haraka.h): s0 = unpacklo_epi32(s0, s1), s1 = unpackhi_epi32(s0, s1).
VC_FN void mix2(V128& s0, V128& s1) {
    const V128 lo = fromDw(dw(s0, 0), dw(s1, 0), dw(s0, 1), dw(s1, 1));
    s1 = fromDw(dw(s0, 2), dw(s1, 2), dw(s0, 3), dw(s1, 3));
    s0 = lo;
}

// Fills the AES T-tables (1024 words).
inline void buildAesTables(uint32_t* t) {
    uint8_t sbox[256];
    uint8_t p = 1, q = 1;
    do {  // standard generator-based S-box construction
        p = uint8_t(p ^ (p << 1) ^ (p & 0x80 ? 0x1B : 0));
        q ^= uint8_t(q << 1);
        q ^= uint8_t(q << 2);
        q ^= uint8_t(q << 4);
        if (q & 0x80) q ^= 0x09;
        const uint8_t x = uint8_t(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^ ((q << 3) | (q >> 5)) ^
                                  ((q << 4) | (q >> 4)));
        sbox[p] = uint8_t(x ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    for (int i = 0; i < 256; ++i) {
        const uint32_t s = sbox[i], s2 = uint32_t(uint8_t((s << 1) ^ (s & 0x80 ? 0x1B : 0))), s3 = s2 ^ s;
        const uint32_t w = s2 | (s << 8) | (s << 16) | (s3 << 24);
        t[i] = w;
        t[256 + i] = (w << 8) | (w >> 24);
        t[512 + i] = (w << 16) | (w >> 16);
        t[768 + i] = (w << 24) | (w >> 8);
    }
}

// One CLHash over the 64-byte buffer. Key must provide load(int) and store(int, V128)
// over the 552 key entries; the loop mutates it exactly as the reference does.
template <bool V23, class Key>
VC_FN uint64_t clhash(Key& key, const V128 buf[4], const uint32_t* t) {
    const V128 pc[4] = {vx(buf[0], buf[2]), vx(buf[1], buf[3]), buf[2], buf[3]};
    V128 acc = key.load(int(kKeyMask) + 2);

    for (int i = 0; i < 32; ++i) {
        const uint64_t selector = acc.lo;
        const int prand = int((selector >> 5) & kKeyMask);
        const int prandex = int((selector >> 32) & kKeyMask);
        const int pi = int(selector & 3);
        const V128 P = pc[pi];        // *pbuf
        const V128 A = pc[pi ^ 1];    // *(pbuf - (((selector & 1) << 1) - 1))
        V128 vR, vX;                  // values stored at prand / prandex this round

        switch (selector & 0x1c) {
            case 0: {
                const V128 temp1 = key.load(prandex);
                acc = vx(clmulLoHi(vx(temp1, A)), acc);
                const V128 tempa2 = vx(mulhrs(acc, temp1), temp1);
                const V128 temp12 = key.load(prand);
                key.store(prand, vR = tempa2);
                acc = vx(clmulLoHi(vx(temp12, P)), acc);
                key.store(prandex, vX = vx(mulhrs(acc, temp12), temp12));
                break;
            }
            case 4: {
                const V128 temp1 = key.load(prand);
                acc = vx(clmulLoHi(vx(temp1, P)), acc);
                acc = vx(clmulLoHi(P), acc);
                const V128 tempa2 = vx(mulhrs(acc, temp1), temp1);
                const V128 temp12 = key.load(prandex);
                key.store(prandex, vX = tempa2);
                acc = vx(vx(temp12, A), acc);
                key.store(prand, vR = vx(mulhrs(acc, temp12), temp12));
                break;
            }
            case 8: {
                const V128 temp1 = key.load(prandex);
                acc = vx(vx(temp1, P), acc);
                const V128 tempa2 = vx(mulhrs(acc, temp1), temp1);
                const V128 temp12 = key.load(prand);
                key.store(prand, vR = tempa2);
                acc = vx(clmulLoHi(vx(temp12, A)), acc);
                acc = vx(clmulLoHi(A), acc);
                key.store(prandex, vX = vx(mulhrs(acc, temp12), temp12));
                break;
            }
            case 0xc: {
                const V128 temp1 = key.load(prand);
                acc = vx(vx(temp1, A), acc);
                const int64_t dividend = int64_t(acc.lo);
                acc = vx(modulo(dividend, selector), acc);
                const V128 tempa2 = vx(mulhrs(acc, temp1), temp1);
                if (dividend & 1) {
                    const V128 temp12 = key.load(prandex);
                    key.store(prandex, vX = tempa2);
                    acc = vx(clmulLoHi(vx(temp12, P)), acc);
                    acc = vx(clmulLoHi(P), acc);
                    key.store(prand, vR = vx(mulhrs(acc, temp12), temp12));
                } else {
                    const V128 tempb3 = key.load(prandex);
                    key.store(prandex, vX = tempa2);
                    key.store(prand, vR = tempb3);
                    acc = vx(P, acc);
                }
                break;
            }
            case 0x10: {
                V128 temp1 = A, temp2 = P;
                for (int r = 0; r < 12; r += 4) {  // AES2 at round-key offsets 0, 4, 8, each followed by MIX2
                    temp1 = aesenc(temp1, key.load(prand + r), t);
                    temp2 = aesenc(temp2, key.load(prand + r + 1), t);
                    temp1 = aesenc(temp1, key.load(prand + r + 2), t);
                    temp2 = aesenc(temp2, key.load(prand + r + 3), t);
                    mix2(temp1, temp2);
                }
                acc = vx(temp2, vx(temp1, acc));
                const V128 tempa1 = key.load(prand);
                const V128 tempa3 = vx(tempa1, mulhrs(acc, tempa1));
                const V128 tempa4 = key.load(prandex);
                key.store(prandex, vX = tempa3);
                key.store(prand, vR = tempa4);
                break;
            }
            case 0x14: {
                uint64_t rounds = selector >> 61;
                int rc = prand;
                int aesOffset = 0;
                do {
                    if (selector & (0x10000000ULL << rounds)) {
                        const V128 onekey = key.load(rc++);
                        acc = vx(clmulLoHi(vx(onekey, (rounds & 1) ? P : A)), acc);
                    } else {
                        V128 onekey = key.load(rc++);
                        V128 temp2 = (rounds & 1) ? A : P;
                        onekey = aesenc(onekey, key.load(rc + aesOffset), t);
                        temp2 = aesenc(temp2, key.load(rc + aesOffset + 1), t);
                        onekey = aesenc(onekey, key.load(rc + aesOffset + 2), t);
                        temp2 = aesenc(temp2, key.load(rc + aesOffset + 3), t);
                        aesOffset += 4;
                        mix2(onekey, temp2);
                        acc = vx(temp2, vx(onekey, acc));
                    }
                } while (rounds--);
                const V128 tempa1 = key.load(prand);
                const V128 tempa3 = vx(tempa1, mulhrs(acc, tempa1));
                const V128 tempa4 = key.load(prandex);
                key.store(prandex, vX = tempa3);
                key.store(prand, vR = tempa4);
                break;
            }
            case 0x18: {
                uint64_t rounds = selector >> 61;
                int rc = prand;
                V128 onekey;
                do {
                    if (selector & (0x10000000ULL << rounds)) {
                        onekey = vx(key.load(rc++), (rounds & 1) ? P : A);
                        acc = vx(modulo(int64_t(onekey.lo), selector), acc);
                    } else {
                        onekey = clmulLoHi(vx(key.load(rc++), (rounds & 1) ? A : P));
                        acc = vx(mulhrs(acc, onekey), acc);
                    }
                } while (rounds--);
                const V128 tempa4 = vx(key.load(prandex), acc);
                key.store(prandex, vX = onekey);
                key.store(prand, vR = tempa4);
                break;
            }
            default: {  // 0x1c
                const V128 temp2 = key.load(prandex);
                acc = vx(clmulLoHi(vx(P, temp2)), acc);
                const V128 tempa2 = vx(mulhrs(acc, temp2), temp2);
                const V128 tempa3 = key.load(prand);
                key.store(prand, vR = tempa2);
                acc = vx(vx(tempa3, acc), A);
                key.store(prandex, vX = vx(mulhrs(acc, tempa3), tempa3));
                break;
            }
        }

        if (V23) {
            // load(prand) ^ load(prandex) is vR ^ vX, or 0 when both name the same entry.
            const V128 keyx = prand == prandex ? V128{0, 0} : vx(vR, vX);
            const V128 rcst{uint64_t(i + 1), ~0ull};
            const V128 p = pc[pi], q = pc[pi ^ 1], px = pc[pi ^ 2], qx = pc[pi ^ 3];
            const V128 clp = clmulLoHi(vx(vx(p, qx), keyx));
            const V128 clq = clmulLoHi(vx(vx(q, px), vx(vx(p, clp), rcst)));
            acc = vx(acc, vx(vx(clp, clq), rcst));
        }
    }

    // lazyLengthHash(1024, 64), then precompReduction64.
    acc = vx(acc, clmul64(64, 1024));
    const V128 q2 = clmul64(acc.hi, 0x1B);
    // _mm_shuffle_epi8(table, q2 >> 64): byte j of the result is table[q2.hi byte j] (only the low qword matters).
    const uint8_t table[16] = {0, 27, 54, 45, 108, 119, 90, 65, 216, 195, 238, 245, 180, 175, 130, 153};
    uint64_t q3 = 0;
    for (int j = 0; j < 8; ++j) {
        const uint8_t idx = uint8_t(q2.hi >> (8 * j));
        if (!(idx & 0x80)) q3 |= uint64_t(table[idx & 15]) << (8 * j);
    }
    return q3 ^ q2.lo ^ acc.lo;
}

VC_FN V128 pick4(const V128& a, const V128& b, const V128& c, const V128& d, int i) {
    return i == 0 ? a : i == 1 ? b : i == 2 ? c : d;
}

// The same function as clhash(), restructured for SIMT execution: threads of a
// warp take different round types, and every distinct code path costs the whole
// warp. Here the five "straight" round types (0, 4, 8, 0xc, 0x1c) share one
// skeleton with per-case operand selects, and the three looping types (0x10,
// 0x14, 0x18) share one loop body; each key load and store still happens in the
// reference order for its case.
template <bool V23, class Key>
VC_FN uint64_t clhashSimt(Key& key, const V128 buf[4], const uint32_t* t) {
    const V128 pc0 = vx(buf[0], buf[2]), pc1 = vx(buf[1], buf[3]), pc2 = buf[2], pc3 = buf[3];
    // clmulLoHi of each buffer lane (cases 4, 8 and 0xc use one of them)
    const V128 cp0 = clmulLoHi(pc0), cp1 = clmulLoHi(pc1), cp2 = clmulLoHi(pc2), cp3 = clmulLoHi(pc3);
    V128 acc = key.load(int(kKeyMask) + 2);

    for (int i = 0; i < 32; ++i) {
        const uint64_t selector = acc.lo;
        const int prand = int((selector >> 5) & kKeyMask);
        const int prandex = int((selector >> 32) & kKeyMask);
        const int pi = int(selector & 3);
        const int c = int(selector >> 2) & 7;  // case 0x00, 0x04, .. 0x1c
        const V128 P = pick4(pc0, pc1, pc2, pc3, pi);
        const V128 A = pick4(pc0, pc1, pc2, pc3, pi ^ 1);
        V128 vR, vX;

        if (c <= 3 || c == 7) {
            const bool firstX = c == 0 || c == 2 || c == 7;  // first entry read: prandex, else prand
            const int fp = firstX ? prandex : prand, op = firstX ? prand : prandex;
            const bool useA1 = c == 0 || c == 3;
            const V128 F = key.load(fp);
            const V128 in1 = vx(F, useA1 ? A : P);
            const V128 cl1 = clmulLoHi(in1);
            acc = vx(acc, (c == 0 || c == 1 || c == 7) ? cl1 : in1);
            if (c == 1) acc = vx(acc, pick4(cp0, cp1, cp2, cp3, pi));  // clmul(P)
            bool even = false;
            if (c == 3) {
                const int64_t dividend = int64_t(acc.lo);
                acc = vx(modulo(dividend, selector), acc);
                even = !(dividend & 1);
            }
            const V128 t2 = vx(mulhrs(acc, F), F);
            const V128 S = key.load(op);
            key.store(op, t2);
            const V128 in2 = vx(S, useA1 ? P : A);
            const V128 cl2 = clmulLoHi(in2);
            V128 m2 = even ? P : (c == 1 || c == 7) ? in2 : cl2;
            if (!even && c == 2) m2 = vx(m2, pick4(cp0, cp1, cp2, cp3, pi ^ 1));  // clmul(A)
            if (!even && c == 3) m2 = vx(m2, pick4(cp0, cp1, cp2, cp3, pi));      // clmul(P)
            acc = vx(acc, m2);
            const V128 fin = even ? S : vx(mulhrs(acc, S), S);
            key.store(fp, fin);
            vR = firstX ? t2 : fin;
            vX = firstX ? fin : t2;
        } else {  // 0x10 (c 4), 0x14 (c 5), 0x18 (c 6)
            const uint64_t rounds = selector >> 61;
            const int nIter = c == 4 ? 3 : int(rounds) + 1;
            int rc = prand, aesOff = 0;
            V128 t1 = A, t2 = P, onekey{0, 0};
            for (int j = 0; j < nIter; ++j) {
                const uint64_t r = c == 4 ? 0 : rounds - uint64_t(j);  // the reference's countdown
                const bool bit = (selector & (0x10000000ULL << r)) != 0;
                const bool odd = r & 1;
                V128 K{0, 0};
                if (c != 4) K = key.load(rc++);
                if (c == 4 || (c == 5 && !bit)) {  // AES2 + MIX2
                    V128 s1 = c == 4 ? t1 : K, s2 = c == 4 ? t2 : (odd ? A : P);
                    const int kb = c == 4 ? prand + 4 * j : rc + aesOff;
                    s1 = aesenc(s1, key.load(kb), t);
                    s2 = aesenc(s2, key.load(kb + 1), t);
                    s1 = aesenc(s1, key.load(kb + 2), t);
                    s2 = aesenc(s2, key.load(kb + 3), t);
                    mix2(s1, s2);
                    if (c == 4) {
                        t1 = s1;
                        t2 = s2;
                    } else {
                        aesOff += 4;
                        acc = vx(s2, vx(s1, acc));
                    }
                } else if (c == 6 && bit) {  // modulo
                    onekey = vx(K, odd ? P : A);
                    acc = vx(modulo(int64_t(onekey.lo), selector), acc);
                } else {  // carry-less multiply: 0x14 with the bit set, 0x18 without
                    const V128 cl = clmulLoHi(vx(K, ((c == 5) == odd) ? P : A));
                    if (c == 5) {
                        acc = vx(cl, acc);
                    } else {
                        onekey = cl;
                        acc = vx(mulhrs(acc, cl), acc);
                    }
                }
            }
            if (c == 4) acc = vx(t2, vx(t1, acc));
            const V128 LR = key.load(prand), LX = key.load(prandex);
            vX = c == 6 ? onekey : vx(LR, mulhrs(acc, LR));
            vR = c == 6 ? vx(LX, acc) : LX;
            key.store(prandex, vX);
            key.store(prand, vR);
        }

        if (V23) {
            const V128 keyx = prand == prandex ? V128{0, 0} : vx(vR, vX);
            const V128 rcst{uint64_t(i + 1), ~0ull};
            const V128 p = P, q = A, px = pick4(pc0, pc1, pc2, pc3, pi ^ 2), qx = pick4(pc0, pc1, pc2, pc3, pi ^ 3);
            const V128 clp = clmulLoHi(vx(vx(p, qx), keyx));
            const V128 clq = clmulLoHi(vx(vx(q, px), vx(vx(p, clp), rcst)));
            acc = vx(acc, vx(vx(clp, clq), rcst));
        }
    }

    acc = vx(acc, clmul64(64, 1024));
    const V128 q2 = clmul64(acc.hi, 0x1B);
    const uint8_t table[16] = {0, 27, 54, 45, 108, 119, 90, 65, 216, 195, 238, 245, 180, 175, 130, 153};
    uint64_t q3 = 0;
    for (int j = 0; j < 8; ++j) {
        const uint8_t idx = uint8_t(q2.hi >> (8 * j));
        if (!(idx & 0x80)) q3 |= uint64_t(table[idx & 15]) << (8 * j);
    }
    return q3 ^ q2.lo ^ acc.lo;
}

// Keyed Haraka512 with feed-forward and truncation (as BRSMiner's
// haraka512KeyedFull): 5 rounds of AES4 + MIX4 with 40 round keys from the key
// starting at entry `first`. Writes the 32-byte hash as four little-endian words.
template <class Key>
VC_FN void haraka512Keyed(Key& key, int first, const V128 in[4], const uint32_t* t, uint64_t out[4]) {
    V128 s0 = in[0], s1 = in[1], s2 = in[2], s3 = in[3];
    for (int r = 0; r < 40; r += 8) {
        s0 = aesenc(s0, key.load(first + r), t);
        s1 = aesenc(s1, key.load(first + r + 1), t);
        s2 = aesenc(s2, key.load(first + r + 2), t);
        s3 = aesenc(s3, key.load(first + r + 3), t);
        s0 = aesenc(s0, key.load(first + r + 4), t);
        s1 = aesenc(s1, key.load(first + r + 5), t);
        s2 = aesenc(s2, key.load(first + r + 6), t);
        s3 = aesenc(s3, key.load(first + r + 7), t);
        // MIX4
        const V128 tmp = fromDw(dw(s0, 0), dw(s1, 0), dw(s0, 1), dw(s1, 1));
        const V128 n0 = fromDw(dw(s0, 2), dw(s1, 2), dw(s0, 3), dw(s1, 3));
        const V128 n1 = fromDw(dw(s2, 0), dw(s3, 0), dw(s2, 1), dw(s3, 1));
        const V128 n2 = fromDw(dw(s2, 2), dw(s3, 2), dw(s2, 3), dw(s3, 3));
        s3 = fromDw(dw(n0, 0), dw(n2, 0), dw(n0, 1), dw(n2, 1));
        s0 = fromDw(dw(n0, 2), dw(n2, 2), dw(n0, 3), dw(n2, 3));
        s2 = fromDw(dw(n1, 2), dw(tmp, 2), dw(n1, 3), dw(tmp, 3));
        s1 = fromDw(dw(n1, 0), dw(tmp, 0), dw(n1, 1), dw(tmp, 1));
    }
    s0 = vx(s0, in[0]);
    s1 = vx(s1, in[1]);
    s2 = vx(s2, in[2]);
    s3 = vx(s3, in[3]);
    out[0] = s0.hi;  // TRUNCSTORE
    out[1] = s1.hi;
    out[2] = s2.lo;
    out[3] = s3.lo;
}

// The whole per-nonce finalisation: `state` is the sponge state after the
// absorbed prefix (bytes 0..31 chaining value, 32.. the final partial block of
// `tail` bytes with the nonce already written) and the 16-byte FillExtra
// applied. Returns the hash as four little-endian 64-bit words.
// Simt selects clhashSimt (the GPU's) instead of the reference-shaped clhash.
template <bool V23, bool Simt, class Key>
VC_FN void finish(Key& key, const V128 state[4], int tail, const uint32_t* t, uint64_t out[4]) {
    V128 buf[4] = {state[0], state[1], state[2], state[3]};
    const uint64_t inter = Simt ? clhashSimt<V23>(key, buf, t) : clhash<V23>(key, buf, t);
    // FillExtra(&intermediate, 8): bytes [32 + tail, 64) <- repeated intermediate.
    if (tail == 15) {  // standard Verus headers: byte 47, then two copies rotated by one byte
        const uint64_t rot = (inter >> 8) | (inter << 56);
        buf[2].hi = (buf[2].hi & 0x00FFFFFFFFFFFFFFull) | (inter << 56);
        buf[3] = V128{rot, rot};
    } else {
        uint8_t* b = reinterpret_cast<uint8_t*>(buf);
        for (int p = 32 + tail, j = 0; p < 64; ++p, j = (j + 1) & 7) b[p] = uint8_t(inter >> (8 * j));
    }
    haraka512Keyed(key, int(inter & kKeyMask), buf, t, out);
}

}  // namespace brs::verus_core
