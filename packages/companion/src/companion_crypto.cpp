#include "companion_crypto.hpp"

#include <climits>
#include <memory>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace xs::companion {
namespace {

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY *p) const { EVP_PKEY_free(p); }
};

struct EvpPkeyCtxDeleter {
    void operator()(EVP_PKEY_CTX *c) const { EVP_PKEY_CTX_free(c); }
};

using UniqueEvpPkey = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;
using UniqueEvpPkeyCtx = std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter>;

bool is_all_zero_ct(const uint8_t *buf, size_t len) {
    uint8_t acc = 0;
    for (size_t i = 0; i < len; ++i) acc |= buf[i];
    return acc == 0;
}

}  // namespace

bool openssl_random_bytes(uint8_t *out, size_t len) {
    if (!out || len == 0 || len > static_cast<size_t>(INT_MAX)) return false;
    return RAND_bytes(out, static_cast<int>(len)) == 1;
}

bool openssl_generate_x25519(KeyPair &out) {
    out = {};
    UniqueEvpPkeyCtx ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr));
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) <= 0) return false;

    EVP_PKEY *raw_key = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &raw_key) <= 0 || !raw_key) return false;
    UniqueEvpPkey key(raw_key);

    size_t priv_len = out.priv.size();
    size_t pub_len = out.pub.size();
    if (EVP_PKEY_get_raw_private_key(key.get(), out.priv.data(), &priv_len) != 1 ||
        priv_len != out.priv.size() ||
        EVP_PKEY_get_raw_public_key(key.get(), out.pub.data(), &pub_len) != 1 ||
        pub_len != out.pub.size()) {
        openssl_cleanse(out.priv.data(), out.priv.size());
        out = {};
        return false;
    }
    return true;
}

bool openssl_x25519_derive(const std::array<uint8_t, kKeyBytes> &priv,
                           const std::array<uint8_t, kKeyBytes> &peer_pub,
                           std::array<uint8_t, kKeyBytes> &shared_out) {
    shared_out.fill(0);
    if (is_all_zero_ct(peer_pub.data(), peer_pub.size())) return false;

    UniqueEvpPkey local_key(
        EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, priv.data(), priv.size()));
    UniqueEvpPkey remote_key(
        EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer_pub.data(), peer_pub.size()));
    if (!local_key || !remote_key) return false;

    UniqueEvpPkeyCtx ctx(EVP_PKEY_CTX_new(local_key.get(), nullptr));
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) <= 0 ||
        EVP_PKEY_derive_set_peer(ctx.get(), remote_key.get()) <= 0) {
        return false;
    }

    size_t derived_len = shared_out.size();
    if (EVP_PKEY_derive(ctx.get(), shared_out.data(), &derived_len) <= 0 ||
        derived_len != shared_out.size() ||
        is_all_zero_ct(shared_out.data(), shared_out.size())) {
        openssl_cleanse(shared_out.data(), shared_out.size());
        return false;
    }
    return true;
}

bool openssl_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t msg_len,
                         std::array<uint8_t, kKeyBytes> &mac_out) {
    mac_out.fill(0);
    if (!key || key_len == 0 || key_len > static_cast<size_t>(INT_MAX)) return false;
    static constexpr uint8_t kEmpty = 0;
    const uint8_t *data = (msg && msg_len > 0) ? msg : &kEmpty;
    unsigned int out_len = static_cast<unsigned int>(mac_out.size());
    unsigned char *res =
        HMAC(EVP_sha256(), key, static_cast<int>(key_len), data, msg_len, mac_out.data(), &out_len);
    if (!res || out_len != mac_out.size()) {
        openssl_cleanse(mac_out.data(), mac_out.size());
        return false;
    }
    return true;
}

bool openssl_sha256(const uint8_t *data, size_t len, std::array<uint8_t, kKeyBytes> &digest_out) {
    digest_out.fill(0);
    static constexpr uint8_t kEmpty = 0;
    const uint8_t *input = (data && len > 0) ? data : &kEmpty;
    unsigned int out_len = static_cast<unsigned int>(digest_out.size());
    if (EVP_Digest(input, len, digest_out.data(), &out_len, EVP_sha256(), nullptr) != 1 ||
        out_len != digest_out.size()) {
        digest_out.fill(0);
        return false;
    }
    return true;
}

bool openssl_constant_time_eq(const uint8_t *a, const uint8_t *b, size_t len) {
    if (!a || !b) return false;
    if (len == 0) return true;
    return CRYPTO_memcmp(a, b, len) == 0;
}

void openssl_cleanse(void *ptr, size_t len) {
    if (ptr && len > 0) OPENSSL_cleanse(ptr, len);
}

CryptoOps openssl_crypto_ops() {
    CryptoOps ops;
    ops.random_bytes = openssl_random_bytes;
    ops.generate_x25519 = openssl_generate_x25519;
    ops.x25519_derive = openssl_x25519_derive;
    ops.hmac_sha256 = openssl_hmac_sha256;
    ops.sha256 = openssl_sha256;
    ops.constant_time_eq = openssl_constant_time_eq;
    ops.cleanse = openssl_cleanse;
    return ops;
}

}  // namespace xs::companion
