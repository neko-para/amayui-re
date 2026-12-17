#include "loader/sha256.h"

#include <cstring>

namespace age::engine::loader {
namespace {

constexpr u32 kRoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

inline u32 rotr(u32 value, unsigned shift) {
    return (value >> shift) | (value << (32u - shift));
}

void compress(u32 state[8], const u8 block[64]) {
    u32 w[64];
    for (unsigned i = 0; i < 16; ++i) {
        const u8* p = block + i * 4u;
        w[i] = (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
               (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
    }
    for (unsigned i = 16; i < 64; ++i) {
        const u32 s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const u32 s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    u32 a = state[0];
    u32 b = state[1];
    u32 c = state[2];
    u32 d = state[3];
    u32 e = state[4];
    u32 f = state[5];
    u32 g = state[6];
    u32 h = state[7];
    for (unsigned i = 0; i < 64; ++i) {
        const u32 s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const u32 ch = (e & f) ^ (~e & g);
        const u32 t1 = h + s1 + ch + kRoundConstants[i] + w[i];
        const u32 s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const u32 maj = (a & b) ^ (a & c) ^ (b & c);
        const u32 t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

}  // namespace

std::array<u8, 32> sha256(const void* data, std::size_t size) {
    u32 state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    const u8* p = static_cast<const u8*>(data);
    std::size_t remaining = size;
    while (remaining >= 64) {
        compress(state, p);
        p += 64;
        remaining -= 64;
    }

    u8 tail[128] = {};
    if (remaining != 0) {
        std::memcpy(tail, p, remaining);
    }
    tail[remaining] = 0x80u;
    const std::size_t blocks = (remaining + 1u + 8u <= 64) ? 1u : 2u;
    const u64 bit_length = static_cast<u64>(size) * 8u;
    for (unsigned i = 0; i < 8; ++i) {
        tail[blocks * 64u - 1u - i] = static_cast<u8>((bit_length >> (8u * i)) & 0xffu);
    }
    for (std::size_t i = 0; i < blocks; ++i) {
        compress(state, tail + i * 64u);
    }

    std::array<u8, 32> digest{};
    for (unsigned i = 0; i < 8; ++i) {
        digest[i * 4u + 0u] = static_cast<u8>((state[i] >> 24) & 0xffu);
        digest[i * 4u + 1u] = static_cast<u8>((state[i] >> 16) & 0xffu);
        digest[i * 4u + 2u] = static_cast<u8>((state[i] >> 8) & 0xffu);
        digest[i * 4u + 3u] = static_cast<u8>(state[i] & 0xffu);
    }
    return digest;
}

std::array<u8, 32> sha256(const std::vector<u8>& data) {
    return sha256(data.data(), data.size());
}

std::string to_hex(const u8* bytes, std::size_t n) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(n * 2u);
    for (std::size_t i = 0; i < n; ++i) {
        text.push_back(kDigits[bytes[i] >> 4]);
        text.push_back(kDigits[bytes[i] & 0x0fu]);
    }
    return text;
}

std::string to_hex(const std::array<u8, 32>& digest) {
    return to_hex(digest.data(), digest.size());
}

std::string sha256_hex(const void* data, std::size_t size) {
    return to_hex(sha256(data, size));
}

}  // namespace age::engine::loader
