#pragma once

// VerusHash 2.2 / 2.3 (Verus Coin, VRSC): a Haraka512 sponge over the serialized
// block header, finished with VerusCLHash (carry-less multiplication over an
// 8.6 KB key derived from the sponge state) and a keyed Haraka512. Version 2.3
// (solution version >= 9) adds a mixing step to every CLHash round.
// Built on the reference Haraka / CLHash code from VerusCoin/nheqminer.

#include <cstddef>
#include <cstdint>

namespace brs::verus {

// AES-NI, PCLMULQDQ and AVX are required (the reference "optimized" path).
bool cpuSupported();

class Hasher {
public:
    Hasher();
    ~Hasher();
    Hasher(const Hasher&) = delete;
    Hasher& operator=(const Hasher&) = delete;

    // Selects the CLHash variant: 2.3 for solution version >= 9, otherwise 2.2.
    void setVersion23(bool v23) { v23_ = v23; }
    bool version23() const { return v23_; }
    // Solution version 9 and later are hashed with VerusHash 2.3.
    static bool usesV23(uint8_t solutionVersion) { return solutionVersion >= 9; }

    // Full VerusHash of `data` (e.g. a serialized header + solution).
    void hash(const uint8_t* data, size_t len, uint8_t out[32]);

    // Mining: absorb everything once, then re-hash with different values in
    // the final partial block (for a 1344-byte solution: its last 15 bytes,
    // which hold the miner's nonce space).
    bool prepare(const uint8_t* data, size_t len);
    // Bytes of data in the final partial block (15 for standard Verus headers).
    size_t tailLength() const { return pos_; }
    // Overwrites 4 bytes at `offset` within the final partial block and hashes.
    void mine(size_t offset, uint32_t value, uint8_t out[32]);
    // Fast path: returns only the most significant 32-bit word of the hash
    // (little-endian word 7); if `out` is non-null the full hash is also written.
    uint32_t mineTop(size_t offset, uint32_t value, uint8_t* out);

    // After prepare(): the 64-byte sponge state with the 16-byte FillExtra
    // applied (the nonce bytes as last written), and the job's unmutated key
    // (kKeyBytes). Used to hand the work to the GPU.
    static constexpr size_t kKeyBytes = 8832;
    void exportState(uint8_t out[64]) const;
    const uint8_t* key() const { return key_; }

private:
    alignas(32) uint8_t buf1_[64];
    alignas(32) uint8_t buf2_[64];
    uint8_t* cur_;
    uint8_t* res_;
    size_t pos_ = 0;
    uint8_t* key_ = nullptr;  // key | refresh copy | mutation scratch
    uint8_t seed_[32];
    bool haveSeed_ = false;
    bool v23_ = false;

    uint64_t clhash();

    void reset();
    void write(const uint8_t* data, size_t len);
    void fillExtra(const uint8_t* src, size_t srcLen);
    void genKey();
    void fixup();
    void finish(uint8_t out[32]);
};

}  // namespace brs::verus
