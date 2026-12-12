#include "hash/VerusHash.h"

#include <cpuid.h>
#include <x86intrin.h>

#include <cstdlib>
#include <cstring>
#include <mutex>

extern "C" {
#include "verus/haraka.h"
}
#include "verus/verus_clhash.h"

namespace brs::verus {

namespace {

constexpr size_t kKeySize = VERUSKEYSIZE;    // 8832 bytes, a multiple of 32
static_assert(kKeySize == Hasher::kKeyBytes, "Verus key size");
constexpr size_t kRefresh = 8192;            // keymask(kKeySize) + 1: the part CLHash mutates
constexpr uint64_t kKeyMask = kRefresh - 1;

// Full keyed Haraka512 (feed-forward + truncation). The vendored
// haraka512_keyed is the reference miner's shortcut that only produces the
// most significant 32-bit word, used here as a fast pre-filter.
void haraka512KeyedFull(unsigned char* out, const unsigned char* in, const u128* rc) {
    u128 s[4], tmp;
    s[0] = LOAD(in);
    s[1] = LOAD(in + 16);
    s[2] = LOAD(in + 32);
    s[3] = LOAD(in + 48);
    AES4(s[0], s[1], s[2], s[3], 0);
    MIX4(s[0], s[1], s[2], s[3]);
    AES4(s[0], s[1], s[2], s[3], 8);
    MIX4(s[0], s[1], s[2], s[3]);
    AES4(s[0], s[1], s[2], s[3], 16);
    MIX4(s[0], s[1], s[2], s[3]);
    AES4(s[0], s[1], s[2], s[3], 24);
    MIX4(s[0], s[1], s[2], s[3]);
    AES4(s[0], s[1], s[2], s[3], 32);
    MIX4(s[0], s[1], s[2], s[3]);
    s[0] = _mm_xor_si128(s[0], LOAD(in));
    s[1] = _mm_xor_si128(s[1], LOAD(in + 16));
    s[2] = _mm_xor_si128(s[2], LOAD(in + 32));
    s[3] = _mm_xor_si128(s[3], LOAD(in + 48));
    TRUNCSTORE(out, s[0], s[1], s[2], s[3]);
}

void initConstants() {
    static std::once_flag once;
    std::call_once(once, [] { load_constants(); });
}

}  // namespace

bool cpuSupported() {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return false;
    return (c & bit_AES) && (c & bit_PCLMUL) && (c & bit_AVX);
}

Hasher::Hasher() {
    initConstants();
    void* p = nullptr;
    if (posix_memalign(&p, 32, kKeySize * 2) != 0) std::abort();
    key_ = static_cast<uint8_t*>(p);
    std::memset(key_, 0, kKeySize * 2);
    reset();
}

Hasher::~Hasher() { std::free(key_); }

void Hasher::reset() {
    std::memset(buf1_, 0, sizeof(buf1_));
    cur_ = buf1_;
    res_ = buf2_;
    pos_ = 0;
}

// Haraka512 sponge: bytes 0..31 hold the chaining value, 32..63 the next
// 32 bytes of input.
void Hasher::write(const uint8_t* data, size_t len) {
    size_t p = 0;
    while (p < len) {
        size_t room = 32 - pos_;
        if (len - p >= room) {
            std::memcpy(cur_ + 32 + pos_, data + p, room);
            haraka512(res_, cur_);
            std::swap(cur_, res_);
            p += room;
            pos_ = 0;
        } else {
            std::memcpy(cur_ + 32 + pos_, data + p, len - p);
            pos_ += len - p;
            p = len;
        }
    }
}

// Fills the rest of the input half with copies of `src` (CVerusHashV2::FillExtra).
void Hasher::fillExtra(const uint8_t* src, size_t srcLen) {
    size_t p = pos_;
    size_t left = 32 - p;
    while (left > 0) {
        size_t n = left > srcLen ? srcLen : left;
        std::memcpy(cur_ + 32 + p, src, n);
        p += n;
        left -= n;
    }
}

// Key = Haraka256 chain seeded with the sponge state; keep a refresh copy of the
// mutable part and zero the scratch that lists mutated entries.
void Hasher::genKey() {
    if (!haveSeed_ || std::memcmp(seed_, cur_, 32) != 0) {
        uint8_t* k = key_;
        const uint8_t* src = cur_;
        for (size_t i = 0; i < kKeySize / 32; ++i) {
            haraka256(k, src);
            src = k;
            k += 32;
        }
        std::memcpy(seed_, cur_, 32);
        haveSeed_ = true;
    } else {
        std::memcpy(key_, key_ + kKeySize, kRefresh);
    }
    std::memcpy(key_ + kKeySize, key_, kRefresh);
    std::memset(key_ + kKeySize + kRefresh, 0, kKeySize - kRefresh);
}

// Undo CLHash's in-place key mutations (pointers recorded in the scratch area).
void Hasher::fixup() {
    __m128i** pp = reinterpret_cast<__m128i**>(key_ + kKeySize + kRefresh);
    const size_t ofs = kKeySize / 16;
    for (__m128i* p = *pp; p; p = *++pp) _mm_store_si128(p, _mm_load_si128(p + ofs));
}

uint64_t Hasher::clhash() {
    __m128i** scratch = reinterpret_cast<__m128i**>(key_ + kKeySize + kRefresh);
    return v23_ ? verusclhash_sv2_3(key_, cur_, kKeyMask, scratch) : verusclhash_sv2_2(key_, cur_, kKeyMask, scratch);
}

void Hasher::finish(uint8_t out[32]) {
    uint64_t intermediate = clhash();
    fillExtra(reinterpret_cast<const uint8_t*>(&intermediate), 8);
    const u128* k = reinterpret_cast<const u128*>(key_) + (intermediate & (kKeyMask >> 4));
    haraka512KeyedFull(out, cur_, k);
    fixup();
}

uint32_t Hasher::mineTop(size_t offset, uint32_t value, uint8_t* out) {
    std::memcpy(cur_ + 32 + offset, &value, 4);
    fillExtra(cur_, 16);
    uint64_t intermediate = clhash();
    fillExtra(reinterpret_cast<const uint8_t*>(&intermediate), 8);
    const u128* k = reinterpret_cast<const u128*>(key_) + (intermediate & (kKeyMask >> 4));
    alignas(16) uint8_t quick[32];
    haraka512_keyed(quick, cur_, k);  // only word 7 is computed
    uint32_t top;
    std::memcpy(&top, quick + 28, 4);
    if (out) haraka512KeyedFull(out, cur_, k);  // same (still mutated) key as CLHash left it
    fixup();
    return top;
}

void Hasher::hash(const uint8_t* data, size_t len, uint8_t out[32]) {
    reset();
    write(data, len);
    fillExtra(cur_, 16);
    genKey();
    finish(out);
}

bool Hasher::prepare(const uint8_t* data, size_t len) {
    reset();
    write(data, len);
    if (pos_ < 4) return false;  // the nonce space must lie inside the final partial block
    genKey();
    return true;
}

void Hasher::exportState(uint8_t out[64]) const {
    std::memcpy(out, cur_, 64);
    for (size_t p = pos_, j = 0; p < 32; ++p, j = (j + 1) % 16) out[32 + p] = cur_[j];
}

void Hasher::mine(size_t offset, uint32_t value, uint8_t out[32]) {
    std::memcpy(cur_ + 32 + offset, &value, 4);
    fillExtra(cur_, 16);
    finish(out);
}

}  // namespace brs::verus
