#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace axm {

using Bytes = std::vector<uint8_t>;

std::string toHex(const uint8_t* data, size_t len);
inline std::string toHex(const Bytes& b) { return toHex(b.data(), b.size()); }
bool fromHex(const std::string& hex, Bytes& out);

// Split on a single-character separator. Empty input yields an empty vector.
std::vector<std::string> split(const std::string& s, char sep);
// Split on `sep`, treating "#<sep>" as a literal separator character.
std::vector<std::string> splitEscaped(const std::string& s, char sep);
// Undo "#;" / "#!" escapes after all splitting is done.
std::string unescape(const std::string& s);
std::string trim(const std::string& s);
std::string toLower(std::string s);
bool parseBool(const std::string& s, bool& out);

uint64_t nowMs();
std::string formatHashrate(double hps);

// Unsigned 256-bit integer, little-endian 64-bit limbs (limb 0 = least significant).
struct U256 {
    std::array<uint64_t, 4> w{0, 0, 0, 0};

    static U256 fromLE(const uint8_t b[32]);
    void toLE(uint8_t b[32]) const;
    bool operator<=(const U256& o) const;
    bool isZero() const { return !(w[0] | w[1] | w[2] | w[3]); }
};

}  // namespace axm
