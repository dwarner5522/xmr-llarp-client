#pragma once

// Builds the data VerusHash absorbs for one Verus job and turns a found counter
// into a share. Shared by the CPU workers and the GPU searcher so both use the
// same nonce layout.
//
// Current (PBaaS) solutions are hashed in canonical form: header fields other
// than version and time are zeroed, as are the MMR roots in the solution
// descriptor, and the miner's work lives in the solution's last 15 bytes:
// nNonce[0..7) | nNonce[20..24) | 32-bit counter.

#include <cstdint>

#include "Job.h"
#include "Util.h"

namespace brs::verus {

struct Work {
    Bytes header;            // the pool's 140-byte header with our part of nNonce
    Bytes data;              // what VerusHash absorbs; the counter is at data.size() - 4
    uint8_t space[15] = {};  // the solution's last 15 bytes, counter bytes zero
    size_t n1 = 0;           // pool extranonce length
    bool v23 = false;        // VerusHash 2.3 (solution version >= 9)
};

// `round` fills our 32 bits of nNonce (bytes 20..23, or right after a longer
// extranonce); every (worker, round) pair must be unique within a job.
// CPU workers use (thread id << 20) | n, GPUs (0xF00 + ordinal) << 20 | n.
void buildWork(const Job& job, uint32_t round, Work& w);

// Byte offset of the counter within the hasher's final partial block.
constexpr size_t kCounterOffset = 11;

Share makeShare(const Job& job, const Work& w, uint32_t counter, const uint8_t hash[32]);

}  // namespace brs::verus
