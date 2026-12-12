#include "Util.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace axm {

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

}  // namespace axm
