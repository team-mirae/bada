import CryptoKit
import Foundation

/// bada-tide major 2's cryptography (docs/bada-tide-v2.md §4): HMAC-SHA-256 for the challenge, the
/// session keys and the request tags; ChaCha20 (RFC 8439, block counter 0) for what the keyboard
/// sends. Pure, so the tests can check it against the published vectors.
enum TideCrypto {
    static func sha256(_ data: [UInt8]) -> [UInt8] { Array(SHA256.hash(data: data)) }

    /// HMAC-SHA-256 of the parts joined.
    static func hmac(_ key: [UInt8], _ parts: [UInt8]...) -> [UInt8] {
        var h = HMAC<SHA256>(key: SymmetricKey(data: key))
        for p in parts { h.update(data: p) }
        return Array(h.finalize())
    }

    /// x XOR ChaCha20(key, nonce), the block counter starting at 0.
    static func chacha20(key: [UInt8], nonce: [UInt8], _ data: [UInt8]) -> [UInt8] {
        precondition(key.count == 32 && nonce.count == 12)
        func words(_ b: [UInt8]) -> [UInt32] {
            stride(from: 0, to: b.count, by: 4).map { (i: Int) -> UInt32 in
                var w = UInt32(b[i + 3])
                w = w << 8 | UInt32(b[i + 2])
                w = w << 8 | UInt32(b[i + 1])
                return w << 8 | UInt32(b[i])
            }
        }
        let k = words(key), n = words(nonce)
        var out = [UInt8]()
        out.reserveCapacity(data.count)
        var block: UInt32 = 0
        while out.count < data.count {
            var s: [UInt32] = [0x6170_7865, 0x3320_646E, 0x7962_2D32, 0x6B20_6574]
            s += k
            s.append(block)
            s += n
            var x = s
            func q(_ a: Int, _ b: Int, _ c: Int, _ d: Int) {
                x[a] &+= x[b]; x[d] ^= x[a]; x[d] = x[d] << 16 | x[d] >> 16
                x[c] &+= x[d]; x[b] ^= x[c]; x[b] = x[b] << 12 | x[b] >> 20
                x[a] &+= x[b]; x[d] ^= x[a]; x[d] = x[d] << 8 | x[d] >> 24
                x[c] &+= x[d]; x[b] ^= x[c]; x[b] = x[b] << 7 | x[b] >> 25
            }
            for _ in 0..<10 {
                q(0, 4, 8, 12); q(1, 5, 9, 13); q(2, 6, 10, 14); q(3, 7, 11, 15)
                q(0, 5, 10, 15); q(1, 6, 11, 12); q(2, 7, 8, 13); q(3, 4, 9, 14)
            }
            for i in 0..<16 {
                let w = x[i] &+ s[i]
                for j in 0..<4 where out.count < data.count {
                    out.append(data[out.count] ^ UInt8(truncatingIfNeeded: w >> (8 * UInt32(j))))
                }
            }
            block &+= 1
        }
        return out
    }

    /// Bytes equal, in time that doesn't depend on where they differ.
    static func equal(_ a: [UInt8], _ b: [UInt8]) -> Bool {
        guard a.count == b.count else { return false }
        return zip(a, b).reduce(0) { $0 | ($1.0 ^ $1.1) } == 0
    }

    static func le32(_ n: UInt32) -> [UInt8] { (0..<4).map { UInt8(truncatingIfNeeded: n >> (8 * $0)) } }

    // MARK: §4

    /// `auth`'s tag: HMAC(K, "tide-auth" ‖ Nk ‖ Nh)[0..16].
    static func authTag(key: [UInt8], nk: [UInt8], nh: [UInt8]) -> [UInt8] {
        Array(hmac(key, Array("tide-auth".utf8), nk, nh).prefix(16))
    }

    /// `unpair`'s tag (§3): erases the slot of the key that made it.
    static func unpairTag(key: [UInt8], nk: [UInt8], nh: [UInt8]) -> [UInt8] {
        Array(hmac(key, Array("tide-unpair".utf8), nk, nh).prefix(16))
    }

    /// The session's keys: Kmac and Kenc.
    static func sessionKeys(key: [UInt8], nk: [UInt8], nh: [UInt8]) -> (kmac: [UInt8], kenc: [UInt8]) {
        (hmac(key, Array("tide-mac".utf8), nk, nh), hmac(key, Array("tide-enc".utf8), nk, nh))
    }

    /// `state`'s tag: HMAC(Kmac, 03 ‖ ctr ‖ mode profile caps take)[0..12].
    static func stateTag(kmac: [UInt8], ctr: UInt32, body: [UInt8]) -> [UInt8] {
        Array(hmac(kmac, [0x03], le32(ctr), body).prefix(12))
    }

    /// The nonce of a state reply ('R', with its request's counter) or a key event ('E', with its seq).
    static func nonce(_ direction: Character, _ n: UInt32) -> [UInt8] {
        [direction.asciiValue ?? 0, 0, 0, 0] + le32(n) + [0, 0, 0, 0]
    }
}
