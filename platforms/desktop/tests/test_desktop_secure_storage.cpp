// Deterministic host tests for DesktopSecureStorage: key classification, versioned envelope
// encode/decode, corrupt envelope fail-closed rejection, legacy plain tokens.json migration,
// and fail-safe fallback for both Envelope (DPAPI) and Keychain (macOS/libsecret) modes.
#include <cstdio>
#include <map>
#include <memory>
#include <string>

#include "adapters/desktop_secure_storage.hpp"

using namespace xs;
using namespace xs::desktop;

namespace {

int g_checks = 0;
int g_fail = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        ++g_checks;                                                                     \
        auto _a = (a);                                                                  \
        auto _b = (b);                                                                  \
        if (!(_a == _b)) {                                                              \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                               \
    } while (0)

class MemoryStorage : public ports::StoragePort {
public:
    Result<std::optional<std::string>> load(const std::string &key) override {
        return load_bounded(key, kMaxDesktopSecretBytes);
    }
    Result<std::optional<std::string>> load_bounded(const std::string &key,
                                                    size_t max_bytes) override {
        auto it = files.find(key);
        if (it == files.end()) return std::optional<std::string>{};
        if (it->second.size() > max_bytes) {
            return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
        }
        return std::optional<std::string>{it->second};
    }
    Result<void> save(const std::string &key, const std::string &value) override {
        files[key] = value;
        ++gen;
        return Result<void>{};
    }
    Result<void> remove(const std::string &key) override {
        files.erase(key);
        ++gen;
        return Result<void>{};
    }
    std::string cache_path(const std::string &key) override { return "/cache/" + key; }

    std::map<std::string, std::string> files;
    uint64_t gen = 0;
};

class FakeEnvelopeBackend final : public DesktopSecretBackend {
public:
    SecretBackendMode mode() const override { return SecretBackendMode::Envelope; }
    const char *name() const override { return "fake-dpapi"; }

    SecretStatus protect(std::string_view plaintext, std::string &out_protected) override {
        if (unavailable) return SecretStatus::Unavailable;
        out_protected.clear();
        out_protected.reserve(plaintext.size() + 4u);
        out_protected.append("ENC:");
        for (char c : plaintext) out_protected.push_back(static_cast<char>(c ^ 0x5A));
        return SecretStatus::Ok;
    }

    SecretStatus unprotect(std::string_view protected_bytes, std::string &out_plaintext) override {
        if (fail_unprotect || protected_bytes.size() < 4u ||
            protected_bytes.substr(0, 4u) != "ENC:") {
            return SecretStatus::Error;
        }
        out_plaintext.clear();
        out_plaintext.reserve(protected_bytes.size() - 4u);
        for (size_t i = 4u; i < protected_bytes.size(); ++i) {
            out_plaintext.push_back(static_cast<char>(protected_bytes[i] ^ 0x5A));
        }
        return SecretStatus::Ok;
    }

    bool unavailable = false;
    bool fail_unprotect = false;
};

class FakeKeychainBackend final : public DesktopSecretBackend {
public:
    SecretBackendMode mode() const override { return SecretBackendMode::Keychain; }
    const char *name() const override { return "fake-keychain"; }

    SecretStatus store(std::string_view key, std::string_view plaintext) override {
        if (unavailable) return SecretStatus::Unavailable;
        items[std::string(key)] = std::string(plaintext);
        return SecretStatus::Ok;
    }

    SecretStatus load(std::string_view key, std::string &out_plaintext) override {
        if (unavailable) return SecretStatus::Unavailable;
        auto it = items.find(std::string(key));
        if (it == items.end()) return SecretStatus::NotFound;
        out_plaintext = it->second;
        return SecretStatus::Ok;
    }

    SecretStatus erase(std::string_view key) override {
        if (unavailable) return SecretStatus::Unavailable;
        items.erase(std::string(key));
        return SecretStatus::Ok;
    }

    std::map<std::string, std::string> items;
    bool unavailable = false;
};

void test_key_classification_and_envelope_codec() {
    CHECK(is_protected_secret_key("tokens.json"));
    CHECK(is_protected_secret_key("accounts/acct-1/tokens.json"));
    CHECK(!is_protected_secret_key("settings.json"));
    CHECK(!is_protected_secret_key("accounts.json"));
    CHECK(!is_protected_secret_key("favorites.json"));
    CHECK(!is_protected_secret_key("other_tokens.json"));
    CHECK(!is_protected_secret_key("/tokens.json"));

    for (const std::string &sample : {
             std::string("a"),
             std::string("ab"),
             std::string("abc"),
             std::string("{\"refresh_token\":\"secret-123\"}"),
             std::string("\x00\x01\xfe\xff\x80\x7f", 6),
         }) {
        const std::string env = encode_secret_envelope(sample);
        CHECK(is_secret_envelope(env));
        std::string decoded;
        CHECK(decode_secret_envelope(env, decoded));
        CHECK_EQ(decoded, sample);
    }

    std::string bad;
    CHECK(!is_secret_envelope("{\"plain\":true}"));
    CHECK(!decode_secret_envelope("{\"plain\":true}", bad));
    CHECK(!decode_secret_envelope("OXCSEC1\nnot-valid-base64!!!\n", bad));
    CHECK(!decode_secret_envelope("OXCSEC1\nABC\n", bad));
    CHECK(!decode_secret_envelope("OXCSEC1\nA=AA\n", bad));
    CHECK(!decode_secret_envelope("OXCSEC1\n", bad));
}

void test_envelope_mode_migration_and_fallback() {
    MemoryStorage disk;
    auto backend_owned = std::make_unique<FakeEnvelopeBackend>();
    FakeEnvelopeBackend *backend = backend_owned.get();
    DesktopSecureStorage secure(disk, std::move(backend_owned));

    CHECK_EQ(std::string(secure.backend_name()), std::string("fake-dpapi"));
    CHECK_EQ(secure.backend_mode(), SecretBackendMode::Envelope);

    // Non-token key passes through verbatim without encryption.
    CHECK(static_cast<bool>(secure.save("settings.json", "{\"hud\":1}")));
    CHECK_EQ(disk.files["settings.json"], std::string("{\"hud\":1}"));

    // Protected token key saves as OXCSEC1 envelope (never plaintext on disk).
    const std::string token_json = "{\"refresh\":\"r1\",\"access\":\"a1\"}";
    CHECK(static_cast<bool>(secure.save("tokens.json", token_json)));
    CHECK(is_secret_envelope(disk.files["tokens.json"]));
    CHECK(disk.files["tokens.json"].find("r1") == std::string::npos);

    auto loaded = secure.load("tokens.json");
    CHECK(static_cast<bool>(loaded) && loaded->has_value());
    CHECK_EQ(**loaded, token_json);

    // Corrupt envelope fails closed (never leaks ciphertext as JSON).
    disk.files["tokens.json"] = "OXCSEC1\n!!!!\n";
    auto corrupt = secure.load("tokens.json");
    CHECK(!corrupt);
    CHECK_EQ(corrupt.error().code, std::string("storage.decrypt_failed"));

    // Unprotect error also fails closed.
    CHECK(static_cast<bool>(secure.save("tokens.json", token_json)));
    backend->fail_unprotect = true;
    auto dec_fail = secure.load("tokens.json");
    CHECK(!dec_fail);
    CHECK_EQ(dec_fail.error().code, std::string("storage.decrypt_failed"));
    backend->fail_unprotect = false;

    // Transparent migration from legacy plain tokens.json (multi-account path too).
    const std::string legacy_key = "accounts/acct2/tokens.json";
    const std::string legacy_json = "{\"refresh\":\"legacy\"}";
    disk.files[legacy_key] = legacy_json;
    auto migrated = secure.load(legacy_key);
    CHECK(static_cast<bool>(migrated) && migrated->has_value());
    CHECK_EQ(**migrated, legacy_json);
    CHECK(is_secret_envelope(disk.files[legacy_key]));

    // Fail-safe fallback when DPAPI is unavailable on save.
    backend->unavailable = true;
    CHECK(static_cast<bool>(secure.save("tokens.json", token_json)));
    CHECK_EQ(disk.files["tokens.json"], token_json);
    auto fb_load = secure.load("tokens.json");
    CHECK(static_cast<bool>(fb_load) && fb_load->has_value());
    CHECK_EQ(**fb_load, token_json);
}

void test_keychain_mode_migration_and_fallback() {
    MemoryStorage disk;
    auto backend_owned = std::make_unique<FakeKeychainBackend>();
    FakeKeychainBackend *kc = backend_owned.get();
    DesktopSecureStorage secure(disk, std::move(backend_owned));

    CHECK_EQ(std::string(secure.backend_name()), std::string("fake-keychain"));
    CHECK_EQ(secure.backend_mode(), SecretBackendMode::Keychain);

    // Save stores in keychain and removes plain file from disk.
    disk.files["tokens.json"] = "{\"stale\":true}";
    const uint64_t gen0 = secure.write_generation();
    const std::string tok = "{\"refresh\":\"kc-token\"}";
    CHECK(static_cast<bool>(secure.save("tokens.json", tok)));
    CHECK(secure.write_generation() > gen0);
    CHECK(disk.files.count("tokens.json") == 0u);
    CHECK_EQ(kc->items["tokens.json"], tok);

    auto loaded = secure.load("tokens.json");
    CHECK(static_cast<bool>(loaded) && loaded->has_value());
    CHECK_EQ(**loaded, tok);

    // Remove deletes from both keychain and disk.
    CHECK(static_cast<bool>(secure.remove("tokens.json")));
    CHECK(kc->items.count("tokens.json") == 0u);
    CHECK(disk.files.count("tokens.json") == 0u);
    auto gone = secure.load("tokens.json");
    CHECK(static_cast<bool>(gone) && !gone->has_value());

    // Transparent migration from legacy plain file on disk into keychain.
    disk.files["tokens.json"] = "{\"legacy\":\"mig\"}";
    auto mig = secure.load("tokens.json");
    CHECK(static_cast<bool>(mig) && mig->has_value());
    CHECK_EQ(**mig, std::string("{\"legacy\":\"mig\"}"));
    CHECK_EQ(kc->items["tokens.json"], std::string("{\"legacy\":\"mig\"}"));
    CHECK(disk.files.count("tokens.json") == 0u);

    // Fail-safe fallback when keychain is locked/unavailable.
    kc->unavailable = true;
    CHECK(static_cast<bool>(secure.save("tokens.json", "{\"fallback\":1}")));
    CHECK_EQ(disk.files["tokens.json"], std::string("{\"fallback\":1}"));
    auto fb = secure.load("tokens.json");
    CHECK(static_cast<bool>(fb) && fb->has_value());
    CHECK_EQ(**fb, std::string("{\"fallback\":1}"));
}

void test_linux_default_nonblocking_file_storage() {
#if !defined(_WIN32) && !defined(__APPLE__)
    MemoryStorage disk;
    DesktopSecureStorage secure(disk, create_platform_secret_backend(false));
    CHECK_EQ(secure.backend_mode(), SecretBackendMode::None);
    CHECK_EQ(std::string(secure.backend_name()), std::string("file-0600"));
    CHECK(static_cast<bool>(secure.save("tokens.json", "{\"ok\":true}")));
    CHECK_EQ(disk.files["tokens.json"], std::string("{\"ok\":true}"));
#endif
}

}  // namespace

int main() {
    test_key_classification_and_envelope_codec();
    test_envelope_mode_migration_and_fallback();
    test_keychain_mode_migration_and_fallback();
    test_linux_default_nonblocking_file_storage();
    if (g_fail != 0) {
        std::fprintf(stderr, "desktop-secure-storage: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("desktop-secure-storage: %d checks passed\n", g_checks);
    return 0;
}
