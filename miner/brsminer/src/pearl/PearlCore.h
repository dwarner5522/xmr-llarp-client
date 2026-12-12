#pragma once

// Pearl (PRL) proof-of-useful-work primitives, ported from the reference
// implementation (pearl-research-labs/pearl, zk-pow + pearl-blake3, ISC):
// job key, matrix commitments, low-rank noise, jackpot hashing, difficulty
// bounds, BLAKE3 Merkle multi-proofs and the bincode PlainProof encoding that
// pools verify with `verify_plain_proof`.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace brs::pearl {

using Hash = std::array<uint8_t, 32>;
constexpr size_t kChunk = 1024;   // BLAKE3 chunk / Merkle leaf size
constexpr int kJackpotWords = 16;
constexpr int kJackpotRotate = 13;

Hash blake3(const void* data, size_t len);
Hash blake3Keyed(const void* data, size_t len, const Hash& key);
inline size_t paddedLen(size_t raw) { return (raw + kChunk - 1) / kChunk * kChunk; }

// 6-byte PeriodicPattern encoding of a sorted index list starting at 0
// (port of zk-pow PeriodicPattern::from_list + to_bytes). Returns false if the
// list is not a valid periodic pattern.
bool patternBytes(const std::vector<uint32_t>& list, uint8_t out[6]);

// Jackpot tile shape: rows tr + rowPattern[i] of A, columns tc + colPattern[j]
// of B. The default is the GPU kernel's thread-owned tile (8 x 16): exactly the
// accumulators one thread holds in a 64x64 warp tile of m16n8 MMAs.
struct Config {
    uint32_t k = 4096;
    uint16_t rank = 128;
    std::vector<uint32_t> rowPattern = {0, 8, 16, 24, 32, 40, 48, 56};
    std::vector<uint32_t> colPattern = {0, 1, 8, 9, 16, 17, 24, 25, 32, 33, 40, 41, 48, 49, 56, 57};

    uint32_t h() const { return uint32_t(rowPattern.size()); }
    uint32_t w() const { return uint32_t(colPattern.size()); }
    uint64_t dotLength() const { return k - k % rank; }
    // 52-byte MiningConfiguration encoding (no MoE).
    std::array<uint8_t, 52> bytes() const;
};

// The 76-byte incomplete block header as sent by the pool (wire format).
struct Header {
    std::array<uint8_t, 76> bytes{};
    uint32_t nbits() const;
};

Hash jobKey(const Header& header, const Config& cfg);

// Noise seeds from the matrix roots (A rows m, Bt rows n). certVersion >= 3
// salts the roots first (SeedDerivation::Salted).
struct Seeds {
    Hash bSeed, aSeed;
};
Seeds commitment(const Hash& jobKey, const Hash& rootA, const Hash& rootB, uint32_t m, uint32_t n,
                 uint32_t certVersion);

// Low-rank noise factors. Noise(A)[i][l] = AL[i][p[l][0]] - AL[i][p[l][1]],
// Noise(Bt)[j][l] = BR[j][q[l][0]] - BR[j][q[l][1]].
struct NoiseFactors {
    std::vector<int8_t> aL;              // m x rank
    std::vector<int8_t> bR;              // n x rank
    std::vector<uint32_t> aPerm, bPerm;  // k x 2 index pairs each
};
// Fills rows [rowBegin, rowEnd) of AL (or BR) for the given seed; `isA` picks the label.
void uniformRows(bool isA, const Hash& key, uint32_t rank, size_t rowBegin, size_t rowEnd, int8_t* out);
void permutation(bool isA, const Hash& key, uint32_t k, uint32_t rank, uint32_t* pairsOut);

// 64-byte jackpot -> keyed BLAKE3 with the A noise seed (little-endian 256-bit value).
Hash jackpotHash(const uint32_t jackpot[kJackpotWords], const Hash& aSeed);

// Unsigned 256-bit little-endian limbs.
struct U256 {
    std::array<uint64_t, 4> w{0, 0, 0, 0};
    static U256 fromLE(const uint8_t b[32]);
    static U256 fromBE(const uint8_t b[32]);
    bool operator<=(const U256& o) const;
    double toDouble() const;
};
U256 nbitsToTarget(uint32_t nbits);
// Compact encoding rounding down (never easier than `target`).
uint32_t targetToNbits(const U256& target);
// Jackpot bound for a share/block target: target * h*w*dotLength, saturating.
U256 jackpotBound(uint32_t nbits, const Config& cfg);

// CPU reference: jackpot of the tile at (tr, tc). aNoise / bNoise hold the
// noise rows for the tile's A rows / Bt rows, in pattern order (h x k, w x k).
void tileJackpot(const Config& cfg, const int8_t* A /* m x k */, const int8_t* Bt /* n x k */, uint32_t tr, uint32_t tc,
                 const int8_t* aNoise, const int8_t* bNoise, uint32_t out[kJackpotWords]);
// Noise rows for consecutive rows (rows x k) ...
void noiseRows(const int8_t* factors /* rows x rank */, const uint32_t* perm, uint32_t k, uint32_t rank, size_t rows,
               int8_t* out);
// ... and for a list of row indices (indices.size() x k).
void noiseRowsAt(const int8_t* factors /* all rows x rank */, const uint32_t* perm, uint32_t k, uint32_t rank,
                 const std::vector<uint64_t>& indices, int8_t* out);

struct MerkleProof {
    std::vector<std::array<uint8_t, kChunk>> leafData;
    std::vector<uint64_t> leafIndices;
    uint64_t totalLeaves = 0;
    Hash root{};
    std::vector<Hash> siblings;
};

// BLAKE3 Merkle tree over chunk-padded data (identical to pearl-blake3::MerkleTree).
class MerkleTree {
public:
    // Hashes `len` bytes (a multiple of kChunk) using up to `threads` threads.
    MerkleTree(const uint8_t* data, size_t len, const Hash& key, int threads);
    Hash root() const;
    // Re-hashes chunk `index` (after its bytes changed) and its path to the root.
    void updateChunk(size_t index);
    MerkleProof proof(const std::vector<uint64_t>& leafIndices) const;
    static std::vector<uint64_t> leavesForRows(const std::vector<uint64_t>& rows, uint64_t cols);

private:
    const uint8_t* data_;
    size_t len_;
    Hash key_;
    std::vector<std::vector<Hash>> layers_;
};

struct MatrixProof {
    MerkleProof proof;
    std::vector<uint64_t> rows;
};

struct PlainProof {
    uint64_t m = 0, n = 0, k = 0, rank = 0;
    MatrixProof a, bt;
};

std::vector<uint8_t> serialize(const PlainProof& p);  // bincode (fixint, little-endian)
std::string base64(const std::vector<uint8_t>& data);

}  // namespace brs::pearl
