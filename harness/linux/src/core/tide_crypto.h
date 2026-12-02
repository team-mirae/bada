// The cryptography of bada-tide major 2 (docs/bada-tide-v2.md §4): SHA-256 (FIPS 180-4),
// HMAC-SHA-256 (RFC 2104), ChaCha20 (RFC 8439) and a compare that takes the same time whatever the
// bytes. No dependencies: the core stays free of libraries, and the tests check each against its
// standard's vectors.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace bada::tide::crypto {

using Bytes = std::vector<std::uint8_t>;
using Digest = std::array<std::uint8_t, 32>;

Digest Sha256(const std::uint8_t* data, size_t size);
Digest Sha256(const Bytes& data);

// HMAC-SHA-256 of the parts joined (the spec's `‖`), with `key`.
Digest Hmac(const std::uint8_t* key, size_t key_size, const std::vector<Bytes>& parts);
Digest Hmac(const Bytes& key, const std::vector<Bytes>& parts);

// `data` XOR ChaCha20's key stream (key 32 bytes, nonce 12 bytes), from block `counter`. bada-tide
// uses block counter 0.
Bytes ChaCha20(const std::uint8_t* key, const std::uint8_t* nonce, std::uint32_t counter, const Bytes& data);

// Whether a and b are equal, in a time that depends on their size only.
bool Equal(const std::uint8_t* a, const std::uint8_t* b, size_t size);
bool Equal(const Bytes& a, const Bytes& b);

// Overwrites bytes that held a key, in a way the compiler keeps.
void Wipe(void* data, size_t size);

}  // namespace bada::tide::crypto
