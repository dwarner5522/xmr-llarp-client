#include "Util.h"

#include <openssl/sha.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace brs {

std::string toHex(const uint8_t* data, size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string s(len * 2, '0');
    for (size_t i = 0; i < len; ++i) {
        s[2 * i] = digits[data[i] >> 4];
        s[2 * i + 1] = digits[data[i] & 0xf];
    }
    return s;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool fromHex(const std::string& hex, Bytes& out) {
    if (hex.size() % 2) return false;
    out.resize(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        int hi = hexVal(hex[2 * i]), lo = hexVal(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = uint8_t((hi << 4) | lo);
    }
    return true;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> parts;
    if (s.empty()) return parts;
    size_t start = 0;
    while (true) {
        size_t pos = s.find(sep, start);
        parts.push_back(s.substr(start, pos - start));
        if (pos == std::string::npos) break;
        start = pos + 1;
    }
    return parts;
}

std::vector<std::string> splitEscaped(const std::string& s, char sep) {
    std::vector<std::string> parts;
    if (s.empty()) return parts;
    std::string cur;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '#' && i + 1 < s.size() && (s[i + 1] == ';' || s[i + 1] == '!')) {
            cur += s[i];
            cur += s[i + 1];  // keep escape until final unescape()
            ++i;
        } else if (s[i] == sep) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += s[i];
        }
    }
    parts.push_back(cur);
    return parts;
}

std::string unescape(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '#' && i + 1 < s.size() && (s[i + 1] == ';' || s[i + 1] == '!')) {
            out += s[++i];
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool parseBool(const std::string& s, bool& out) {
    std::string v = toLower(trim(s));
    if (v == "true" || v == "1" || v == "yes" || v == "on") { out = true; return true; }
    if (v == "false" || v == "0" || v == "no" || v == "off") { out = false; return true; }
    return false;
}

uint64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string formatHashrate(double hps) {
    static const char* units[] = {"H/s", "KH/s", "MH/s", "GH/s", "TH/s"};
    int u = 0;
    while (hps >= 1000.0 && u < 4) { hps /= 1000.0; ++u; }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f %s", hps, units[u]);
    return buf;
}

void sha256(const uint8_t* data, size_t len, uint8_t out[32]) { SHA256(data, len, out); }

void sha256d(const uint8_t* data, size_t len, uint8_t out[32]) {
    uint8_t tmp[32];
    SHA256(data, len, tmp);
    SHA256(tmp, 32, out);
}

U256 U256::fromLE(const uint8_t b[32]) {
    U256 r;
    for (int i = 0; i < 4; ++i) {
        uint64_t v = 0;
        for (int j = 7; j >= 0; --j) v = (v << 8) | b[i * 8 + j];
        r.w[i] = v;
    }
    return r;
}

void U256::toLE(uint8_t b[32]) const {
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 8; ++j) b[i * 8 + j] = uint8_t(w[i] >> (8 * j));
}

bool U256::operator<=(const U256& o) const {
    for (int i = 3; i >= 0; --i) {
        if (w[i] != o.w[i]) return w[i] < o.w[i];
    }
    return true;
}

double U256::toDouble() const {
    double r = 0;
    for (int i = 3; i >= 0; --i) r = r * 18446744073709551616.0 + double(w[i]);
    return r;
}

U256 U256::fromDouble(double v) {
    U256 r;
    if (!(v > 0)) return r;
    if (v >= 115792089237316195423570985008687907853269984665640564039457584007913129639935.0) {
        r.w = {~0ULL, ~0ULL, ~0ULL, ~0ULL};
        return r;
    }
    for (int i = 3; i >= 0; --i) {
        double limb = std::ldexp(1.0, 64 * i);
        double q = std::floor(v / limb);
        if (q >= 18446744073709551616.0) q = 18446744073709551615.0;
        r.w[i] = uint64_t(q);
        v -= q * limb;
        if (v < 0) v = 0;
    }
    return r;
}

U256 btcDiff1() {
    U256 r;
    r.w[3] = 0x00000000FFFF0000ULL;
    return r;
}

U256 targetFromDifficulty(double difficulty, double factor) {
    if (difficulty <= 0) difficulty = 1;
    if (factor <= 0) factor = 1;
    return U256::fromDouble(btcDiff1().toDouble() * factor / difficulty);
}

double difficultyFromHash(const U256& hash, double factor) {
    double h = hash.toDouble();
    if (h <= 0) return 0;
    return btcDiff1().toDouble() * factor / h;
}

namespace {

// Little-endian 64-bit limbs, limb 0 least significant.
using Limbs512 = std::array<uint64_t, 8>;

bool decimalToLimbs(const std::string& dec, Limbs512& out) {
    out.fill(0);
    if (dec.empty()) return false;
    for (char ch : dec) {
        if (ch < '0' || ch > '9') return false;
        unsigned __int128 carry = uint64_t(ch - '0');
        for (auto& limb : out) {
            unsigned __int128 v = (unsigned __int128)limb * 10 + carry;
            limb = uint64_t(v);
            carry = v >> 64;
        }
        if (carry) return false;  // overflow
    }
    return true;
}

bool limbsLess(const Limbs512& a, const Limbs512& b) {
    for (int i = 7; i >= 0; --i)
        if (a[i] != b[i]) return a[i] < b[i];
    return false;
}

void limbsSub(Limbs512& a, const Limbs512& b) {
    uint64_t borrow = 0;
    for (int i = 0; i < 8; ++i) {
        uint64_t bi = b[i] + borrow;
        uint64_t nb = (bi < borrow) || (a[i] < bi);
        a[i] -= bi;
        borrow = nb;
    }
}

}  // namespace

bool target512FromDifficulty(const std::string& decimal, uint8_t targetBE[64]) {
    Limbs512 d;
    if (!decimalToLimbs(trim(decimal), d)) return false;
    bool zero = true;
    for (uint64_t l : d) zero = zero && l == 0;
    if (zero) return false;
    // Binary long division of 2^512 - 1 by d.
    Limbs512 q{}, r{};
    for (int bit = 511; bit >= 0; --bit) {
        uint64_t top = r[7] >> 63;
        for (int i = 7; i > 0; --i) r[i] = (r[i] << 1) | (r[i - 1] >> 63);
        r[0] = (r[0] << 1) | 1;  // every bit of the dividend is 1
        if (top || !limbsLess(r, d)) {
            limbsSub(r, d);
            q[bit / 64] |= 1ULL << (bit % 64);
        }
    }
    for (int i = 0; i < 8; ++i)
        for (int b = 0; b < 8; ++b) targetBE[(7 - i) * 8 + (7 - b)] = uint8_t(q[i] >> (8 * b));
    return true;
}

double difficulty512(const uint8_t hashBE[64]) {
    double h = 0;
    for (int i = 0; i < 64; ++i) h = h * 256.0 + hashBE[i];
    return h > 0 ? std::ldexp(1.0, 512) / h : 0;
}

}  // namespace brs
