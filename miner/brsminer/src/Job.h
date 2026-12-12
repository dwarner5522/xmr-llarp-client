#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "Algorithms.h"
#include "Util.h"

namespace brs {

// A unit of work handed to CPU workers. Immutable once published, except for
// the shared nonce counter.
struct Job {
    int block = 0;               // algorithm block index
    uint64_t seq = 0;            // process-wide unique id
    std::string jobId;           // pool job id
    const AlgoInfo* algo = nullptr;
    Protocol protocol = Protocol::Bitcoin;

    Bytes blob;                  // hashing input with a nonce slot
    size_t nonceOffset = 0;      // offset of the 4-byte little-endian nonce
    uint32_t nonceFixed = 0;     // bits forced by the pool (nicehash mode)
    uint32_t nonceMask = 0xFFFFFFFF;

    U256 target;                 // share if hash (little-endian) <= target
    double difficulty = 0;
    double diffFactor = 1;       // for share difficulty reporting
    Bytes seed;                  // RandomX seed hash
    uint64_t height = 0;

    // Bitcoin stratum submit fields
    std::string extranonce2;
    std::string ntime;

    // Quantus: header = 32-byte mining hash, nonce prefix from the pool,
    // share valid when the big-endian 512-bit hash < target512.
    // Pearl: header = 76-byte incomplete block header, target in target512[0..31]
    // (big-endian 256-bit share target), plus the pool's certificate version.
    Bytes header;
    Bytes extranonce;
    uint8_t target512[64] = {0};
    uint32_t certVersion = 0;
    // Verus: blob = 140-byte header with nNonce = pool extranonce || zeros,
    // solution = the pool's solution template, zero-padded to 1344 bytes.
    Bytes solution;

    mutable std::atomic<uint64_t> nonceCounter{0};
    mutable std::atomic<bool> exhausted{false};

    uint64_t nonceSpace() const { return uint64_t(nonceMask) + 1; }
    uint32_t nonceAt(uint64_t counter) const { return nonceFixed | (uint32_t(counter) & nonceMask); }
};

struct Share {
    int block = 0;
    uint64_t jobSeq = 0;
    std::string jobId;
    uint32_t nonce = 0;
    uint8_t hash[32];
    double difficulty = 0;       // actual difficulty of the found hash
    std::string extranonce2;
    std::string ntime;
    // Quantus: the full 64-byte nonce and 64-byte hash, submitted as hex.
    Bytes nonceBytes;
    Bytes result;
    // Pearl: base64 bincode PlainProof.
    std::string payload;
    // Verus: header nonce after the pool extranonce, and the serialized solution.
    std::string nonceHex;
    std::string solutionHex;
};

}  // namespace brs
