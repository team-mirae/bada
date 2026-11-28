// The cryptography of bada-tide's major 2 (docs/bada-tide-v2.md §4), with no dependency: SHA-256
// (FIPS 180-4), HMAC-SHA-256 (RFC 2104), ChaCha20 (RFC 8439) and a compare that takes the same time
// whatever the bytes. Randomness is not here: the helper passes its own (BCryptGenRandom).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace bada::tide::crypto {

using Digest = std::array<std::uint8_t, 32>;
using Bytes = std::vector<std::uint8_t>;

Digest Sha256(const std::uint8_t* data, std::size_t size);
inline Digest Sha256(const Bytes& data) { return Sha256(data.data(), data.size()); }

Digest Hmac(const std::uint8_t* key, std::size_t key_size, const std::uint8_t* data, std::size_t size);
inline Digest Hmac(const Bytes& key, const Bytes& data) { return Hmac(key.data(), key.size(), data.data(), data.size()); }

// XORs `data` with ChaCha20's key stream for `key` (32 bytes) and `nonce` (12 bytes), from block
// `counter`. Encrypts and decrypts.
void ChaCha20(const std::uint8_t* key, const std::uint8_t* nonce, std::uint32_t counter, std::uint8_t* data,
              std::size_t size);

// Whether two runs of bytes are equal, in a time that doesn't depend on where they differ.
bool Equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t size);

// Overwrites bytes that held a key, in a way the compiler keeps.
void Wipe(void* data, std::size_t size);

}  // namespace bada::tide::crypto
