#include "pearl/PearlCore.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <thread>

extern "C" {
#include "blake3/blake3.h"
#include "blake3/blake3_impl.h"
}

namespace brs::pearl {

namespace {

// Domain-separation salts: blake3("pearl/cert-v3/noise-seed/A") and ".../B".
const Hash kSaltA = {0x82, 0x49, 0x40, 0x6c, 0xa0, 0xed, 0x15, 0x16, 0x96, 0x16, 0xf6, 0x92, 0xfc, 0xf0, 0x76, 0xf8,
                     0x92, 0xdb, 0xdb, 0x2a, 0x70, 0x23, 0xb8, 0x52, 0xf0, 0xd4, 0x77, 0x19, 0xc3, 0x90, 0x01, 0x7b};
const Hash kSaltB = {0x11, 0x30, 0x06, 0x32, 0xec, 0x63, 0x01, 0xca, 0x2b, 0xe2, 0xaf, 0x71, 0x8b, 0x3f, 0x4d, 0x4f,
                     0x1a, 0xe9, 0xc6, 0x39, 0x88, 0xe8, 0xcc, 0x04, 0x48, 0x44, 0x30, 0x1d, 0x71, 0xb8, 0x9a, 0xa9};

void keyWords(const Hash& key, uint32_t out[8]) {
    for (int i = 0; i < 8; ++i)
        out[i] = uint32_t(key[4 * i]) | uint32_t(key[4 * i + 1]) << 8 | uint32_t(key[4 * i + 2]) << 16 |
                 uint32_t(key[4 * i + 3]) << 24;
}

// Noise label: "A_tensor" / "B_tensor" zero-padded to 32 bytes.
Hash label(bool isA) {
    Hash h{};
    std::memcpy(h.data(), isA ? "A_tensor" : "B_tensor", 8);
    return h;
}

// get_random_hash: blake3(msg, key) with msg[slot*4..] = (1 + index) LE, msg[32..64] = label.
Hash randomHash(uint64_t index, const Hash& lbl, const Hash& key, int slot) {
    uint8_t msg[64] = {0};
    uint32_t v = uint32_t(int32_t(1 + index));
    std::memcpy(msg + slot * 4, &v, 4);
    std::memcpy(msg + 32, lbl.data(), 32);
    return blake3Keyed(msg, 64, key);
}

template <typename F>
void parallelFor(size_t n, int threads, F&& fn) {
    threads = std::max(1, std::min<int>(threads, int((n + 255) / 256)));
    if (threads == 1) {
        fn(size_t(0), n);
        return;
    }
    std::vector<std::thread> pool;
    size_t per = (n + threads - 1) / threads;
    for (int t = 0; t < threads; ++t) {
        size_t b = per * t, e = std::min(n, b + per);
        if (b >= e) break;
        pool.emplace_back([&fn, b, e] { fn(b, e); });
    }
    for (auto& t : pool) t.join();
}

}  // namespace

Hash blake3(const void* data, size_t len) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    blake3_hasher_update(&h, data, len);
    Hash out;
    blake3_hasher_finalize(&h, out.data(), 32);
    return out;
}

Hash blake3Keyed(const void* data, size_t len, const Hash& key) {
    blake3_hasher h;
    blake3_hasher_init_keyed(&h, key.data());
    blake3_hasher_update(&h, data, len);
    Hash out;
    blake3_hasher_finalize(&h, out.data(), 32);
    return out;
}

bool patternBytes(const std::vector<uint32_t>& list, uint8_t out[6]) {
    // from_list: peel off the smallest period repeatedly.
    if (list.empty() || list[0] != 0) return false;
    for (size_t i = 1; i < list.size(); ++i)
        if (list[i] <= list[i - 1]) return false;
    std::vector<uint32_t> p = list;
    std::vector<std::pair<uint32_t, uint32_t>> shape;  // (stride, length), outermost first
    while (p.size() > 1) {
        bool found = false;
        for (size_t period = 1; period < p.size(); ++period) {
            if (p.size() % period) continue;
            uint32_t stride = p[period];
            bool periodic = true;
            for (size_t i = 0; i + period < p.size() && periodic; ++i) periodic = p[i] + stride == p[i + period];
            if (periodic) {
                shape.emplace_back(stride, uint32_t(p.size() / period));
                p.resize(period);
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    std::reverse(shape.begin(), shape.end());
    uint32_t period = shape.empty() ? 1 : shape.back().first * shape.back().second;
    while (shape.size() < 3) shape.emplace_back(period, 1);
    if (shape.size() > 3) return false;
    // to_bytes
    uint32_t minStride = 1;
    for (int i = 0; i < 3; ++i) {
        auto [stride, length] = shape[i];
        uint32_t factor = stride / minStride;
        if (factor == 0 || factor > 256 || length == 0 || length > 256) return false;
        out[2 * i] = uint8_t(factor - 1);
        out[2 * i + 1] = uint8_t(length - 1);
        minStride = stride * length;
    }
    return true;
}

std::array<uint8_t, 52> Config::bytes() const {
    std::array<uint8_t, 52> b{};
    std::memcpy(&b[0], &k, 4);
    std::memcpy(&b[4], &rank, 2);
    // b[6..8] = MMA type 0 (Int7xInt7ToInt32)
    patternBytes(rowPattern, &b[8]);
    patternBytes(colPattern, &b[14]);
    // b[20..52]: MoE trailer, zero for a standard job.
    return b;
}

uint32_t Header::nbits() const {
    uint32_t v;
    std::memcpy(&v, &bytes[72], 4);
    return v;
}

Hash jobKey(const Header& header, const Config& cfg) {
    uint8_t buf[76 + 52];
    std::memcpy(buf, header.bytes.data(), 76);
    auto c = cfg.bytes();
    std::memcpy(buf + 76, c.data(), 52);
    return blake3(buf, sizeof(buf));
}

Seeds commitment(const Hash& jobKey, const Hash& rootA, const Hash& rootB, uint32_t m, uint32_t n,
                 uint32_t certVersion) {
    Hash a = rootA, b = rootB;
    if (certVersion >= 3) {
        uint8_t msg[64] = {0};
        std::memcpy(msg, rootA.data(), 32);
        std::memcpy(msg + 32, &m, 4);
        a = blake3Keyed(msg, 64, kSaltA);
        std::memset(msg, 0, 64);
        std::memcpy(msg, rootB.data(), 32);
        std::memcpy(msg + 32, &n, 4);
        b = blake3Keyed(msg, 64, kSaltB);
    }
    uint8_t buf[64];
    std::memcpy(buf, jobKey.data(), 32);
    std::memcpy(buf + 32, b.data(), 32);
    Seeds s;
    s.bSeed = blake3(buf, 64);
    std::memcpy(buf, s.bSeed.data(), 32);
    std::memcpy(buf + 32, a.data(), 32);
    s.aSeed = blake3(buf, 64);
    return s;
}

void uniformRows(bool isA, const Hash& key, uint32_t rank, size_t rowBegin, size_t rowEnd, int8_t* out) {
    const Hash lbl = label(isA);
    const uint32_t blocksPerRow = rank / 32;
    for (size_t row = rowBegin; row < rowEnd; ++row) {
        for (uint32_t b = 0; b < blocksPerRow; ++b) {
            Hash h = randomHash(row * blocksPerRow + b, lbl, key, 0);
            for (int i = 0; i < 32; ++i) out[(row - rowBegin) * rank + b * 32 + i] = int8_t((h[i] & 63) - 32);
        }
    }
}

void permutation(bool isA, const Hash& key, uint32_t k, uint32_t rank, uint32_t* pairs) {
    const Hash lbl = label(isA);
    const uint32_t mask = rank - 1;
    for (uint32_t i = 0; i * 8 < k; ++i) {
        Hash h = randomHash(i, lbl, key, 1);
        for (uint32_t j = 0; j < 8 && i * 8 + j < k; ++j) {
            uint32_t u;
            std::memcpy(&u, &h[j * 4], 4);
            uint32_t first = u & mask;
            uint32_t second = first ^ (1 + uint32_t((uint64_t(rank - 1) * u) >> 32));
            pairs[2 * (i * 8 + j)] = first;
            pairs[2 * (i * 8 + j) + 1] = second;
        }
    }
}

Hash jackpotHash(const uint32_t jackpot[kJackpotWords], const Hash& aSeed) {
    uint8_t msg[64];
    std::memcpy(msg, jackpot, 64);  // little-endian words on x86-64
    return blake3Keyed(msg, 64, aSeed);
}

void noiseRows(const int8_t* factors, const uint32_t* perm, uint32_t k, uint32_t rank, size_t rows, int8_t* out) {
    for (size_t r = 0; r < rows; ++r)
        for (uint32_t l = 0; l < k; ++l)
            out[r * k + l] = int8_t(factors[r * rank + perm[2 * l]] - factors[r * rank + perm[2 * l + 1]]);
}

void noiseRowsAt(const int8_t* factors, const uint32_t* perm, uint32_t k, uint32_t rank,
                 const std::vector<uint64_t>& indices, int8_t* out) {
    for (size_t i = 0; i < indices.size(); ++i) noiseRows(factors + indices[i] * rank, perm, k, rank, 1, out + i * k);
}

void tileJackpot(const Config& cfg, const int8_t* A, const int8_t* Bt, uint32_t tr, uint32_t tc, const int8_t* aNoise,
                 const int8_t* bNoise, uint32_t out[kJackpotWords]) {
    const uint32_t k = cfg.k, r = cfg.rank, h = cfg.h(), w = cfg.w();
    std::vector<int32_t> acc(size_t(h) * w, 0);
    std::fill(out, out + kJackpotWords, 0u);
    for (uint32_t ll = r; ll <= k; ll += r) {
        for (uint32_t u = 0; u < h; ++u) {
            const int8_t* a = A + size_t(tr + cfg.rowPattern[u]) * k;
            for (uint32_t v = 0; v < w; ++v) {
                const int8_t* b = Bt + size_t(tc + cfg.colPattern[v]) * k;
                int32_t s = acc[u * w + v];
                for (uint32_t l = ll - r; l < ll; ++l)
                    s += (int32_t(a[l]) + aNoise[u * k + l]) * (int32_t(b[l]) + bNoise[v * k + l]);
                acc[u * w + v] = s;
            }
        }
        uint32_t x = 0;
        for (int32_t v : acc) x ^= uint32_t(v);
        uint32_t tid = (ll / r - 1) % kJackpotWords;
        out[tid] = ((out[tid] << kJackpotRotate) | (out[tid] >> (32 - kJackpotRotate))) ^ x;
    }
}

// ---------------------------------------------------------------------------
// 256-bit helpers
// ---------------------------------------------------------------------------
U256 U256::fromLE(const uint8_t b[32]) {
    U256 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 7; j >= 0; --j) r.w[i] = (r.w[i] << 8) | b[i * 8 + j];
    return r;
}

U256 U256::fromBE(const uint8_t b[32]) {
    uint8_t le[32];
    for (int i = 0; i < 32; ++i) le[i] = b[31 - i];
    return fromLE(le);
}

bool U256::operator<=(const U256& o) const {
    for (int i = 3; i >= 0; --i)
        if (w[i] != o.w[i]) return w[i] < o.w[i];
    return true;
}

double U256::toDouble() const {
    double d = 0;
    for (int i = 3; i >= 0; --i) d = d * 18446744073709551616.0 + double(w[i]);
    return d;
}

static U256 shl(U256 v, unsigned bits) {
    U256 r;
    unsigned limb = bits / 64, bit = bits % 64;
    for (int i = 3; i >= 0; --i) {
        int src = i - int(limb);
        if (src < 0) continue;
        r.w[i] = v.w[src] << bit;
        if (bit && src > 0) r.w[i] |= v.w[src - 1] >> (64 - bit);
    }
    return r;
}

U256 nbitsToTarget(uint32_t nbits) {
    uint32_t exponent = nbits >> 24, mantissa = nbits & 0x00ffffff;
    U256 t;
    if (mantissa == 0 || exponent == 0 || (mantissa & 0x00800000)) return t;
    t.w[0] = mantissa;
    if (exponent <= 3) t.w[0] >>= 8 * (3 - exponent);
    else t = shl(t, 8 * (exponent - 3));
    return t;
}

uint32_t targetToNbits(const U256& target) {
    int bytes = 0;
    for (int i = 255; i >= 0; --i)
        if (target.w[i / 64] >> (i % 64) & 1) {
            bytes = i / 8 + 1;
            break;
        }
    if (bytes == 0) return 0;
    auto byteAt = [&](int idx) -> uint32_t { return idx < 0 ? 0 : uint32_t(target.w[idx / 8] >> (8 * (idx % 8)) & 0xff); };
    uint32_t mantissa = byteAt(bytes - 1) << 16 | byteAt(bytes - 2) << 8 | byteAt(bytes - 3);
    if (mantissa & 0x00800000) {  // would read as negative: shift into the next byte (rounds down)
        mantissa >>= 8;
        ++bytes;
    }
    return uint32_t(bytes) << 24 | mantissa;
}

U256 jackpotBound(uint32_t nbits, const Config& cfg) {
    U256 t = nbitsToTarget(nbits);
    uint64_t factor = uint64_t(cfg.h()) * cfg.w() * cfg.dotLength();
    U256 r;
    unsigned __int128 carry = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 v = (unsigned __int128)t.w[i] * factor + carry;
        r.w[i] = uint64_t(v);
        carry = v >> 64;
    }
    if (carry) r.w = {~0ULL, ~0ULL, ~0ULL, ~0ULL};  // saturate like the reference
    return r;
}

// ---------------------------------------------------------------------------
// Merkle tree
// ---------------------------------------------------------------------------
MerkleTree::MerkleTree(const uint8_t* data, size_t len, const Hash& key, int threads)
    : data_(data), len_(len), key_(key) {
    uint32_t kw[8];
    keyWords(key, kw);
    if (len <= kChunk) {
        layers_.push_back({blake3Keyed(data, len, key)});
        return;
    }
    const size_t chunks = len / kChunk;
    std::vector<Hash> leaves(chunks);
    parallelFor(chunks, threads, [&](size_t b, size_t e) {
        const size_t batch = 64;
        std::vector<const uint8_t*> inputs(batch);
        for (size_t c = b; c < e; c += batch) {
            size_t n = std::min(batch, e - c);
            for (size_t i = 0; i < n; ++i) inputs[i] = data + (c + i) * kChunk;
            blake3_hash_many(inputs.data(), n, kChunk / 64, kw, c, true, KEYED_HASH, CHUNK_START, CHUNK_END,
                             leaves[c].data());
        }
    });
    layers_.push_back(std::move(leaves));

    while (layers_.back().size() > 2) {
        const auto& prev = layers_.back();
        std::vector<Hash> next((prev.size() + 1) / 2);
        const size_t pairs = prev.size() / 2;
        parallelFor(pairs, threads, [&](size_t b, size_t e) {
            const size_t batch = 64;
            std::vector<const uint8_t*> inputs(batch);
            for (size_t p = b; p < e; p += batch) {
                size_t n = std::min(batch, e - p);
                for (size_t i = 0; i < n; ++i) inputs[i] = prev[2 * (p + i)].data();  // left || right are adjacent
                blake3_hash_many(inputs.data(), n, 1, kw, 0, false, KEYED_HASH | PARENT, 0, 0, next[p].data());
            }
        });
        if (prev.size() % 2) next.back() = prev.back();  // odd node is carried up unchanged
        layers_.push_back(std::move(next));
    }
    const auto& last = layers_.back();
    if (last.size() == 2) {
        uint8_t block[64], out[64];
        std::memcpy(block, last[0].data(), 32);
        std::memcpy(block + 32, last[1].data(), 32);
        blake3_compress_xof(kw, block, 64, 0, KEYED_HASH | PARENT | ROOT, out);
        Hash root;
        std::memcpy(root.data(), out, 32);
        layers_.push_back({root});
    }
}

Hash MerkleTree::root() const { return layers_.back()[0]; }

void MerkleTree::updateChunk(size_t index) {
    uint32_t kw[8];
    keyWords(key_, kw);
    if (layers_.size() == 1) {  // single chunk: the root is the plain keyed hash
        layers_[0][0] = blake3Keyed(data_, len_, key_);
        return;
    }
    const uint8_t* input = data_ + index * kChunk;
    blake3_hash_many(&input, 1, kChunk / 64, kw, index, true, KEYED_HASH, CHUNK_START, CHUNK_END,
                     layers_[0][index].data());
    // Recompute the path to the root exactly as the constructor builds it.
    size_t i = index;
    for (size_t level = 1; level < layers_.size(); ++level) {
        const auto& prev = layers_[level - 1];
        auto& cur = layers_[level];
        const size_t parent = i / 2;
        const size_t left = parent * 2, right = left + 1;
        const bool isRoot = level + 1 == layers_.size() && prev.size() == 2;
        if (right >= prev.size()) {
            cur[parent] = prev[left];  // odd node carried up unchanged
        } else {
            uint8_t block[64], out[64];
            std::memcpy(block, prev[left].data(), 32);
            std::memcpy(block + 32, prev[right].data(), 32);
            blake3_compress_xof(kw, block, 64, 0, uint8_t(KEYED_HASH | PARENT | (isRoot ? ROOT : 0)), out);
            std::memcpy(cur[parent].data(), out, 32);
        }
        i = parent;
    }
}

MerkleProof MerkleTree::proof(const std::vector<uint64_t>& leafIndices) const {
    MerkleProof p;
    std::set<uint64_t> current(leafIndices.begin(), leafIndices.end());
    p.totalLeaves = layers_[0].size();
    for (uint64_t i : current) {
        p.leafIndices.push_back(i);
        std::array<uint8_t, kChunk> chunk{};
        size_t start = i * kChunk, end = std::min(len_, start + kChunk);
        std::memcpy(chunk.data(), data_ + start, end - start);
        p.leafData.push_back(chunk);
    }
    uint64_t levelLen = p.totalLeaves;
    size_t level = 0;
    while (levelLen > 1 && !current.empty()) {
        const auto& nodes = layers_[level];
        for (uint64_t i : current) {
            if (i % 2 == 1) {
                if (!current.count(i - 1)) p.siblings.push_back(nodes[i - 1]);
            } else if (!current.count(i + 1) && i + 1 < levelLen) {
                p.siblings.push_back(nodes[i + 1]);
            }
        }
        std::set<uint64_t> up;
        for (uint64_t i : current) up.insert(i / 2);
        current.swap(up);
        levelLen = (levelLen + 1) / 2;
        ++level;
    }
    p.root = root();
    return p;
}

std::vector<uint64_t> MerkleTree::leavesForRows(const std::vector<uint64_t>& rows, uint64_t cols) {
    std::set<uint64_t> s;
    for (uint64_t r : rows) {
        uint64_t first = r * cols / kChunk, last = ((r + 1) * cols - 1) / kChunk;
        for (uint64_t i = first; i <= last; ++i) s.insert(i);
    }
    return {s.begin(), s.end()};
}

// ---------------------------------------------------------------------------
// bincode / base64
// ---------------------------------------------------------------------------
namespace {

struct Writer {
    std::vector<uint8_t> out;
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) out.push_back(uint8_t(v >> (8 * i)));
    }
    void raw(const uint8_t* p, size_t n) { out.insert(out.end(), p, p + n); }
    void merkle(const MerkleProof& m) {
        u64(m.leafData.size());  // Vec<&[u8]>: count, then length-prefixed byte slices
        for (const auto& c : m.leafData) {
            u64(c.size());
            raw(c.data(), c.size());
        }
        u64(m.leafIndices.size());
        for (uint64_t i : m.leafIndices) u64(i);
        u64(m.totalLeaves);
        raw(m.root.data(), 32);
        u64(m.siblings.size());
        for (const auto& s : m.siblings) raw(s.data(), 32);
    }
    void matrix(const MatrixProof& mp) {
        merkle(mp.proof);
        u64(mp.rows.size());
        for (uint64_t r : mp.rows) u64(r);
    }
};

}  // namespace

std::vector<uint8_t> serialize(const PlainProof& p) {
    Writer w;
    w.u64(p.m);
    w.u64(p.n);
    w.u64(p.k);
    w.u64(p.rank);
    w.matrix(p.a);
    w.matrix(p.bt);
    w.out.push_back(0);  // moe: None
    return std::move(w.out);
}

std::string base64(const std::vector<uint8_t>& d) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string s;
    s.reserve((d.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < d.size(); i += 3) {
        uint32_t v = uint32_t(d[i]) << 16 | uint32_t(d[i + 1]) << 8 | d[i + 2];
        s += t[v >> 18];
        s += t[v >> 12 & 63];
        s += t[v >> 6 & 63];
        s += t[v & 63];
    }
    if (i < d.size()) {
        uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < d.size() ? uint32_t(d[i + 1]) << 8 : 0);
        s += t[v >> 18];
        s += t[v >> 12 & 63];
        s += i + 1 < d.size() ? t[v >> 6 & 63] : '=';
        s += '=';
    }
    return s;
}

}  // namespace brs::pearl
