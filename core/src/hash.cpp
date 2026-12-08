#include "hash.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace bts {

namespace {

uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

// FIPS 180-4.
struct Sha256 {
    static constexpr uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

    void block(const uint8_t* p) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    }
    void length(uint8_t* p, uint64_t bits) const {
        for (int i = 0; i < 8; ++i) p[i] = uint8_t(bits >> (56 - 8 * i));
    }
    std::string hex() const {
        std::string s;
        char buf[9];
        for (uint32_t v : h) std::snprintf(buf, sizeof buf, "%08x", v), s += buf;
        return s;
    }
};

// RFC 1321.
struct Md5 {
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};

    void block(const uint8_t* p) {
        static constexpr int r[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                      5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                      4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                      6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
        static const std::array<uint32_t, 64> k = [] {
            std::array<uint32_t, 64> t{};
            for (int i = 0; i < 64; ++i) t[i] = uint32_t(std::fabs(std::sin(double(i + 1))) * 4294967296.0);
            return t;
        }();
        uint32_t m[16];
        for (int i = 0; i < 16; ++i) m[i] = uint32_t(p[4 * i]) | uint32_t(p[4 * i + 1]) << 8 | uint32_t(p[4 * i + 2]) << 16 | uint32_t(p[4 * i + 3]) << 24;
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; ++i) {
            uint32_t f;
            int g;
            if (i < 16) f = (b & c) | (~b & d), g = i;
            else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) % 16;
            else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) % 16;
            else f = c ^ (b | ~d), g = (7 * i) % 16;
            uint32_t t = d;
            d = c, c = b, b = b + rotl(a + f + k[i] + m[g], r[i]), a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d;
    }
    void length(uint8_t* p, uint64_t bits) const {
        for (int i = 0; i < 8; ++i) p[i] = uint8_t(bits >> (8 * i));
    }
    std::string hex() const {
        std::string s;
        char buf[3];
        for (uint32_t v : h)
            for (int i = 0; i < 4; ++i) std::snprintf(buf, sizeof buf, "%02x", (v >> (8 * i)) & 0xff), s += buf;
        return s;
    }
};

// Both are Merkle-Damgard over 64-byte blocks with the same padding; only the length's byte order differs.
template <class H>
std::string digest_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "";
    H hash;
    std::vector<uint8_t> buf(1 << 16);
    uint64_t total = 0;
    size_t have = 0;
    for (;;) {
        in.read(reinterpret_cast<char*>(buf.data() + have), std::streamsize(buf.size() - have));
        size_t n = size_t(in.gcount());
        if (n == 0 && in.bad()) return "";
        total += n;
        have += n;
        size_t whole = have / 64 * 64;
        for (size_t i = 0; i < whole; i += 64) hash.block(buf.data() + i);
        std::memmove(buf.data(), buf.data() + whole, have - whole);
        have -= whole;
        if (!in) break;
    }
    uint8_t tail[128] = {};
    std::memcpy(tail, buf.data(), have);
    tail[have] = 0x80;
    size_t len = have + 1 + 8 <= 64 ? 64 : 128;
    hash.length(tail + len - 8, total * 8);
    hash.block(tail);
    if (len == 128) hash.block(tail + 64);
    return hash.hex();
}

}  // namespace

std::string sha256_file(const fs::path& path) { return digest_file<Sha256>(path); }
std::string md5_file(const fs::path& path) { return digest_file<Md5>(path); }

}  // namespace bts
