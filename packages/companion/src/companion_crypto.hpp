// OpenSSL libcrypto implementation of companion X25519, HMAC-SHA256, SHA-256 and RNG ops.
// Compatible with OpenSSL 1.1.1d (Tizen), 1.1.1q (webOS), 3.5.10 (Android) and 4.x (host).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "application/companion_protocol.hpp"

namespace xs::companion {

bool openssl_random_bytes(uint8_t *out, size_t len);
bool openssl_generate_x25519(KeyPair &out);
bool openssl_x25519_derive(const std::array<uint8_t, kKeyBytes> &priv,
                           const std::array<uint8_t, kKeyBytes> &peer_pub,
                           std::array<uint8_t, kKeyBytes> &shared_out);
bool openssl_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t msg_len,
                         std::array<uint8_t, kKeyBytes> &mac_out);
bool openssl_sha256(const uint8_t *data, size_t len, std::array<uint8_t, kKeyBytes> &digest_out);
bool openssl_constant_time_eq(const uint8_t *a, const uint8_t *b, size_t len);
void openssl_cleanse(void *ptr, size_t len);

CryptoOps openssl_crypto_ops();

}  // namespace xs::companion
