#pragma once

// Quantus QPoW: hash_squeeze_twice(header[32] || nonce[64]) with Poseidon2,
// read as a big-endian 512-bit integer; a share is valid when hash < target,
// target = (2^512 - 1) / difficulty.
//
// Byte encoding (qp-poseidon-core): 4 bytes per field element (little-endian
// u32), then a terminator element carrying any remainder plus a 0x01 byte,
// then sponge padding (1, 0, 0, ...). For the fixed 96-byte input that is:
//   block 0: header words 0..7      block 1: nonce words 0..7
//   block 2: nonce words 8..15      block 3: [1, 1, 0, 0, 0, 0, 0, 0]
// The digest is state[0..3] (little-endian u64 each); squeezing again gives
// the next 32 bytes.

#include <cstdint>
#include <cstring>

#include "hash/Poseidon2.h"

namespace brs::qpow {

BRS_HD uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

BRS_HD uint64_t bswap64(uint64_t v) {
    v = ((v & 0x00FF00FF00FF00FFULL) << 8) | ((v >> 8) & 0x00FF00FF00FF00FFULL);
    v = ((v & 0x0000FFFF0000FFFFULL) << 16) | ((v >> 16) & 0x0000FFFF0000FFFFULL);
    return (v << 32) | (v >> 32);
}

// State after absorbing the header and the first 32 nonce bytes.
inline void midstate(const uint8_t header[32], const uint8_t nonceHigh[32], uint64_t out[12]) {
    for (int i = 0; i < 12; ++i) out[i] = 0;
    uint32_t w[8];
    for (int i = 0; i < 8; ++i) w[i] = le32(header + 4 * i);
    poseidon2::absorbWords(out, w);
    for (int i = 0; i < 8; ++i) w[i] = le32(nonceHigh + 4 * i);
    poseidon2::absorbWords(out, w);
}

// Absorbs the low 32 nonce bytes (as words) and the padding block, leaving the
// first squeeze in state[0..3]. Shared by the kernel and the host.
BRS_HD void finishFirstSqueeze(uint64_t s[12], const uint32_t nonceLowWords[8]) {
    poseidon2::absorbWords(s, nonceLowWords);
    s[0] = poseidon2::add(s[0], 1);  // terminator element
    s[1] = poseidon2::add(s[1], 1);  // sponge padding
    poseidon2::permute(s);
}

// Full 64-byte QPoW hash (big-endian 512-bit integer as bytes).
inline void hash(const uint8_t header[32], const uint8_t nonce[64], uint8_t out[64]) {
    uint64_t s[12];
    midstate(header, nonce, s);
    uint32_t w[8];
    for (int i = 0; i < 8; ++i) w[i] = le32(nonce + 32 + 4 * i);
    finishFirstSqueeze(s, w);
    for (int half = 0; half < 2; ++half) {
        if (half == 1) poseidon2::permute(s);
        for (int i = 0; i < 4; ++i) {
            uint64_t v = poseidon2::canonical(s[i]);
            for (int b = 0; b < 8; ++b) out[half * 32 + i * 8 + b] = uint8_t(v >> (8 * b));
        }
    }
}

}  // namespace brs::qpow
