#include "tide_crypto.h"

#include <cstring>

namespace bada::tide::crypto {
namespace {

std::uint32_t Rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
std::uint32_t Rotl(std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

constexpr std::uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

// SHA-256 over data given in pieces.
class Sha {
public:
    void Add(const std::uint8_t* data, size_t size) {
        for (size_t i = 0; i < size; ++i) {
            block_[used_++] = data[i];
            if (used_ == 64) {
                Block();
                used_ = 0;
            }
        }
        length_ += static_cast<std::uint64_t>(size);
    }
    Digest Finish() {
        const std::uint64_t bits = length_ * 8;
        const std::uint8_t one = 0x80, zero = 0;
        Add(&one, 1);
        while (used_ != 56) Add(&zero, 1);
        std::uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
        Add(len, 8);
        Digest out;
        for (int i = 0; i < 8; ++i) {
            for (int b = 0; b < 4; ++b) out[static_cast<size_t>(4 * i + b)] = static_cast<std::uint8_t>(h_[i] >> (24 - 8 * b));
        }
        Wipe(block_, sizeof(block_));
        Wipe(h_, sizeof(h_));
        return out;
    }

private:
    void Block() {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = static_cast<std::uint32_t>(block_[4 * i]) << 24 | static_cast<std::uint32_t>(block_[4 * i + 1]) << 16 |
                   static_cast<std::uint32_t>(block_[4 * i + 2]) << 8 | block_[4 * i + 3];
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t t1 = h + (Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
            const std::uint32_t t2 = (Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h_[0] += a, h_[1] += b, h_[2] += c, h_[3] += d, h_[4] += e, h_[5] += f, h_[6] += g, h_[7] += h;
        Wipe(w, sizeof(w));
    }

    std::uint32_t h_[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::uint8_t block_[64] = {};
    size_t used_ = 0;
    std::uint64_t length_ = 0;
};

std::uint32_t Le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}

void Quarter(std::uint32_t* x, int a, int b, int c, int d) {
    x[a] += x[b], x[d] = Rotl(x[d] ^ x[a], 16);
    x[c] += x[d], x[b] = Rotl(x[b] ^ x[c], 12);
    x[a] += x[b], x[d] = Rotl(x[d] ^ x[a], 8);
    x[c] += x[d], x[b] = Rotl(x[b] ^ x[c], 7);
}

}  // namespace

Digest Sha256(const std::uint8_t* data, size_t size) {
    Sha sha;
    sha.Add(data, size);
    return sha.Finish();
}

Digest Sha256(const Bytes& data) { return Sha256(data.data(), data.size()); }

Digest Hmac(const std::uint8_t* key, size_t key_size, const std::vector<Bytes>& parts) {
    std::uint8_t k[64] = {};
    if (key_size > 64) {
        const Digest d = Sha256(key, key_size);
        std::memcpy(k, d.data(), d.size());
    } else if (key_size) {
        std::memcpy(k, key, key_size);
    }
    std::uint8_t pad[64];
    for (int i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x36;
    Sha inner;
    inner.Add(pad, 64);
    for (const Bytes& p : parts) inner.Add(p.data(), p.size());
    const Digest in = inner.Finish();
    for (int i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x5c;
    Sha outer;
    outer.Add(pad, 64);
    outer.Add(in.data(), in.size());
    Wipe(k, sizeof(k));
    Wipe(pad, sizeof(pad));
    return outer.Finish();
}

Digest Hmac(const Bytes& key, const std::vector<Bytes>& parts) { return Hmac(key.data(), key.size(), parts); }

Bytes ChaCha20(const std::uint8_t* key, const std::uint8_t* nonce, std::uint32_t counter, const Bytes& data) {
    Bytes out = data;
    std::uint32_t state[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    for (int i = 0; i < 8; ++i) state[4 + i] = Le32(key + 4 * i);
    for (int i = 0; i < 3; ++i) state[13 + i] = Le32(nonce + 4 * i);
    for (size_t at = 0; at < out.size(); at += 64, ++counter) {
        state[12] = counter;
        std::uint32_t x[16];
        std::memcpy(x, state, sizeof(x));
        for (int round = 0; round < 10; ++round) {
            Quarter(x, 0, 4, 8, 12), Quarter(x, 1, 5, 9, 13), Quarter(x, 2, 6, 10, 14), Quarter(x, 3, 7, 11, 15);
            Quarter(x, 0, 5, 10, 15), Quarter(x, 1, 6, 11, 12), Quarter(x, 2, 7, 8, 13), Quarter(x, 3, 4, 9, 14);
        }
        for (size_t i = 0; i < 64 && at + i < out.size(); ++i) {
            const std::uint32_t word = x[i / 4] + state[i / 4];
            out[at + i] ^= static_cast<std::uint8_t>(word >> (8 * (i % 4)));
        }
        Wipe(x, sizeof(x));
    }
    Wipe(state, sizeof(state));
    return out;
}

bool Equal(const std::uint8_t* a, const std::uint8_t* b, size_t size) {
    std::uint8_t d = 0;
    for (size_t i = 0; i < size; ++i) d |= a[i] ^ b[i];
    return d == 0;
}

bool Equal(const Bytes& a, const Bytes& b) { return a.size() == b.size() && Equal(a.data(), b.data(), a.size()); }

void Wipe(void* data, size_t size) {
    volatile std::uint8_t* p = static_cast<volatile std::uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) p[i] = 0;
}

}  // namespace bada::tide::crypto
