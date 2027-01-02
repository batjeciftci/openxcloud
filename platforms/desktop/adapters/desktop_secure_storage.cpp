#include "adapters/desktop_secure_storage.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#include <wincrypt.h>
#include <dpapi.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#else
#include <dlfcn.h>
#endif

#include "ports/log_port.hpp"

namespace xs::desktop {

namespace {

constexpr char kB64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64_decode_char(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string b64_encode(std::string_view input) {
    std::string out;
    out.reserve(((input.size() + 2u) / 3u) * 4u);
    size_t i = 0;
    while (i + 3u <= input.size()) {
        const uint32_t v = (static_cast<uint32_t>(static_cast<unsigned char>(input[i])) << 16) |
                           (static_cast<uint32_t>(static_cast<unsigned char>(input[i + 1])) << 8) |
                           static_cast<uint32_t>(static_cast<unsigned char>(input[i + 2]));
        out.push_back(kB64Alphabet[(v >> 18) & 0x3fu]);
        out.push_back(kB64Alphabet[(v >> 12) & 0x3fu]);
        out.push_back(kB64Alphabet[(v >> 6) & 0x3fu]);
        out.push_back(kB64Alphabet[v & 0x3fu]);
        i += 3u;
    }
    const size_t rem = input.size() - i;
    if (rem == 1u) {
        const uint32_t v = static_cast<uint32_t>(static_cast<unsigned char>(input[i])) << 16;
        out.push_back(kB64Alphabet[(v >> 18) & 0x3fu]);
        out.push_back(kB64Alphabet[(v >> 12) & 0x3fu]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2u) {
        const uint32_t v = (static_cast<uint32_t>(static_cast<unsigned char>(input[i])) << 16) |
                           (static_cast<uint32_t>(static_cast<unsigned char>(input[i + 1])) << 8);
        out.push_back(kB64Alphabet[(v >> 18) & 0x3fu]);
        out.push_back(kB64Alphabet[(v >> 12) & 0x3fu]);
        out.push_back(kB64Alphabet[(v >> 6) & 0x3fu]);
        out.push_back('=');
    }
    return out;
}

bool b64_decode(std::string_view input, std::string &out) {
    out.clear();
    while (!input.empty() && (input.back() == '\n' || input.back() == '\r')) {
        input.remove_suffix(1);
    }
    if (input.empty() || (input.size() % 4u) != 0u) return false;
    out.reserve((input.size() / 4u) * 3u);
    for (size_t i = 0; i < input.size(); i += 4u) {
        const int a = b64_decode_char(static_cast<unsigned char>(input[i]));
        const int b = b64_decode_char(static_cast<unsigned char>(input[i + 1]));
        if (a < 0 || b < 0) return false;
        const bool pad2 = (input[i + 2] == '=');
        const bool pad3 = (input[i + 3] == '=');
        if (pad2 && !pad3) return false;
        if ((pad2 || pad3) && (i + 4u != input.size())) return false;
        const int c = pad2 ? 0 : b64_decode_char(static_cast<unsigned char>(input[i + 2]));
        const int d = pad3 ? 0 : b64_decode_char(static_cast<unsigned char>(input[i + 3]));
        if (c < 0 || d < 0) return false;
        const uint32_t v = (static_cast<uint32_t>(a) << 18) | (static_cast<uint32_t>(b) << 12) |
                           (static_cast<uint32_t>(c) << 6) | static_cast<uint32_t>(d);
        out.push_back(static_cast<char>((v >> 16) & 0xffu));
        if (!pad2) out.push_back(static_cast<char>((v >> 8) & 0xffu));
        if (!pad3) out.push_back(static_cast<char>(v & 0xffu));
    }
    return true;
}

#if defined(_WIN32)

class WinDpapiSecretBackend final : public DesktopSecretBackend {
public:
    SecretBackendMode mode() const override { return SecretBackendMode::Envelope; }
    const char *name() const override { return "win32-dpapi"; }

    SecretStatus protect(std::string_view plaintext, std::string &out_protected) override {
        out_protected.clear();
        if (plaintext.size() > static_cast<size_t>(0x7fffffff)) return SecretStatus::Error;
        DATA_BLOB in{};
        in.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(plaintext.data()));
        in.cbData = static_cast<DWORD>(plaintext.size());
        DATA_BLOB out{};
        if (!CryptProtectData(&in, L"OpenXCloud", nullptr, nullptr, nullptr,
                              CRYPTPROTECT_UI_FORBIDDEN, &out)) {
            return SecretStatus::Unavailable;
        }
        out_protected.assign(reinterpret_cast<const char *>(out.pbData),
                             static_cast<size_t>(out.cbData));
        SecureZeroMemory(out.pbData, out.cbData);
        LocalFree(out.pbData);
        return SecretStatus::Ok;
    }

    SecretStatus unprotect(std::string_view protected_bytes, std::string &out_plaintext) override {
        out_plaintext.clear();
        if (protected_bytes.empty() || protected_bytes.size() > static_cast<size_t>(0x7fffffff)) {
            return SecretStatus::Error;
        }
        DATA_BLOB in{};
        in.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(protected_bytes.data()));
        in.cbData = static_cast<DWORD>(protected_bytes.size());
        DATA_BLOB out{};
        if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                                CRYPTPROTECT_UI_FORBIDDEN, &out)) {
            return SecretStatus::Error;
        }
        out_plaintext.assign(reinterpret_cast<const char *>(out.pbData),
                             static_cast<size_t>(out.cbData));
        SecureZeroMemory(out.pbData, out.cbData);
        LocalFree(out.pbData);
        return SecretStatus::Ok;
    }
};

#elif defined(__APPLE__)

class MacKeychainSecretBackend final : public DesktopSecretBackend {
public:
    SecretBackendMode mode() const override { return SecretBackendMode::Keychain; }
    const char *name() const override { return "macos-keychain"; }

    SecretStatus store(std::string_view key, std::string_view plaintext) override {
        CFStringRef cf_svc = CFStringCreateWithCString(
            kCFAllocatorDefault, kDesktopKeychainService, kCFStringEncodingUTF8);
        CFStringRef cf_acct = CFStringCreateWithBytes(
            kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(key.data()),
            static_cast<CFIndex>(key.size()), kCFStringEncodingUTF8, false);
        CFDataRef cf_data = CFDataCreate(
            kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(plaintext.data()),
            static_cast<CFIndex>(plaintext.size()));
        if (!cf_svc || !cf_acct || !cf_data) {
            if (cf_data) CFRelease(cf_data);
            if (cf_acct) CFRelease(cf_acct);
            if (cf_svc) CFRelease(cf_svc);
            return SecretStatus::Unavailable;
        }

        const void *query_keys[] = {kSecClass, kSecAttrService, kSecAttrAccount};
        const void *query_vals[] = {kSecClassGenericPassword, cf_svc, cf_acct};
        CFDictionaryRef query = CFDictionaryCreate(
            kCFAllocatorDefault, query_keys, query_vals, 3,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

        const void *upd_keys[] = {kSecValueData};
        const void *upd_vals[] = {cf_data};
        CFDictionaryRef attrs_to_update = CFDictionaryCreate(
            kCFAllocatorDefault, upd_keys, upd_vals, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

        OSStatus st = SecItemUpdate(query, attrs_to_update);
        if (st == errSecItemNotFound) {
            const void *add_keys[] = {kSecClass, kSecAttrService, kSecAttrAccount,
                                      kSecAttrAccessible, kSecValueData};
            const void *add_vals[] = {kSecClassGenericPassword, cf_svc, cf_acct,
                                      kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly, cf_data};
            CFDictionaryRef add_dict = CFDictionaryCreate(
                kCFAllocatorDefault, add_keys, add_vals, 5,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            st = SecItemAdd(add_dict, nullptr);
            CFRelease(add_dict);
        }

        CFRelease(attrs_to_update);
        CFRelease(query);
        CFRelease(cf_data);
        CFRelease(cf_acct);
        CFRelease(cf_svc);
        if (st != errSecSuccess) {
            LOGW("storage", "macOS Keychain store failed (OSStatus=%d)", static_cast<int>(st));
            return SecretStatus::Unavailable;
        }
        return SecretStatus::Ok;
    }

    SecretStatus load(std::string_view key, std::string &out_plaintext) override {
        out_plaintext.clear();
        CFStringRef cf_svc = CFStringCreateWithCString(
            kCFAllocatorDefault, kDesktopKeychainService, kCFStringEncodingUTF8);
        CFStringRef cf_acct = CFStringCreateWithBytes(
            kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(key.data()),
            static_cast<CFIndex>(key.size()), kCFStringEncodingUTF8, false);
        if (!cf_svc || !cf_acct) {
            if (cf_acct) CFRelease(cf_acct);
            if (cf_svc) CFRelease(cf_svc);
            return SecretStatus::Unavailable;
        }

        const void *keys[] = {kSecClass, kSecAttrService, kSecAttrAccount,
                              kSecReturnData, kSecMatchLimit};
        const void *vals[] = {kSecClassGenericPassword, cf_svc, cf_acct,
                              kCFBooleanTrue, kSecMatchLimitOne};
        CFDictionaryRef query = CFDictionaryCreate(
            kCFAllocatorDefault, keys, vals, 5,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

        CFTypeRef result = nullptr;
        const OSStatus st = SecItemCopyMatching(query, &result);
        CFRelease(query);
        CFRelease(cf_acct);
        CFRelease(cf_svc);

        if (st == errSecItemNotFound) return SecretStatus::NotFound;
        if (st != errSecSuccess || !result || CFGetTypeID(result) != CFDataGetTypeID()) {
            if (result) CFRelease(result);
            LOGW("storage", "macOS Keychain load failed (OSStatus=%d)", static_cast<int>(st));
            return SecretStatus::Unavailable;
        }
        auto data = static_cast<CFDataRef>(result);
        const CFIndex len = CFDataGetLength(data);
        const UInt8 *ptr = CFDataGetBytePtr(data);
        if (ptr && len > 0) {
            out_plaintext.assign(reinterpret_cast<const char *>(ptr), static_cast<size_t>(len));
        }
        CFRelease(result);
        return SecretStatus::Ok;
    }

    SecretStatus erase(std::string_view key) override {
        CFStringRef cf_svc = CFStringCreateWithCString(
            kCFAllocatorDefault, kDesktopKeychainService, kCFStringEncodingUTF8);
        CFStringRef cf_acct = CFStringCreateWithBytes(
            kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(key.data()),
            static_cast<CFIndex>(key.size()), kCFStringEncodingUTF8, false);
        if (!cf_svc || !cf_acct) {
            if (cf_acct) CFRelease(cf_acct);
            if (cf_svc) CFRelease(cf_svc);
            return SecretStatus::Unavailable;
        }

        const void *keys[] = {kSecClass, kSecAttrService, kSecAttrAccount};
        const void *vals[] = {kSecClassGenericPassword, cf_svc, cf_acct};
        CFDictionaryRef query = CFDictionaryCreate(
            kCFAllocatorDefault, keys, vals, 3,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const OSStatus st = SecItemDelete(query);
        CFRelease(query);
        CFRelease(cf_acct);
        CFRelease(cf_svc);
        if (st != errSecSuccess && st != errSecItemNotFound) {
            LOGW("storage", "macOS Keychain erase failed (OSStatus=%d)", static_cast<int>(st));
            return SecretStatus::Unavailable;
        }
        return SecretStatus::Ok;
    }
};

#else

// ABI-compatible subset of libsecret's SecretSchema (libsecret-1.so.0) for optional opt-in
// Linux Secret Service support via dlopen() with zero compile-time dependency on libsecret-dev.
struct LibsecretSchemaAttribute {
    const char *name;
    int type;  // 0 = SECRET_SCHEMA_ATTRIBUTE_STRING
};

struct LibsecretSchema {
    const char *name;
    int flags;  // 0 = SECRET_SCHEMA_NONE
    LibsecretSchemaAttribute attributes[32];
    int reserved;
    void *reserved1;
    void *reserved2;
    void *reserved3;
    void *reserved4;
    void *reserved5;
    void *reserved6;
    void *reserved7;
};

struct GErrorOpaque {
    uint32_t domain;
    int code;
    char *message;
};

using SecretStoreFn = int (*)(const LibsecretSchema *, const char *, const char *, const char *,
                              void *, GErrorOpaque **, ...);
using SecretLookupFn = char *(*)(const LibsecretSchema *, void *, GErrorOpaque **, ...);
using SecretClearFn = int (*)(const LibsecretSchema *, void *, GErrorOpaque **, ...);
using SecretPasswordFreeFn = void (*)(char *);
using GErrorFreeFn = void (*)(GErrorOpaque *);

const LibsecretSchema &openxcloud_libsecret_schema() {
    static const LibsecretSchema kSchema = {
        "io.github.batjeciftci.openxcloud.Token",
        0,
        {
            {"service", 0},
            {"account", 0},
            {nullptr, 0},
        },
        0,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    };
    return kSchema;
}

class LinuxLibsecretBackend final : public DesktopSecretBackend {
public:
    LinuxLibsecretBackend(SecretStoreFn store_fn, SecretLookupFn lookup_fn,
                          SecretClearFn clear_fn, SecretPasswordFreeFn free_fn,
                          GErrorFreeFn err_free_fn)
        : store_fn_(store_fn),
          lookup_fn_(lookup_fn),
          clear_fn_(clear_fn),
          free_fn_(free_fn),
          err_free_fn_(err_free_fn) {}

    SecretBackendMode mode() const override { return SecretBackendMode::Keychain; }
    const char *name() const override { return "linux-libsecret"; }

    SecretStatus store(std::string_view key, std::string_view plaintext) override {
        const std::string key_str(key);
        const std::string val_str(plaintext);
        GErrorOpaque *err = nullptr;
        const int ok = store_fn_(&openxcloud_libsecret_schema(), "default",
                                 "OpenXCloud Session Token", val_str.c_str(), nullptr, &err,
                                 "service", kDesktopKeychainService,
                                 "account", key_str.c_str(), nullptr);
        if (err) {
            err_free_fn_(err);
            return SecretStatus::Unavailable;
        }
        return ok != 0 ? SecretStatus::Ok : SecretStatus::Unavailable;
    }

    SecretStatus load(std::string_view key, std::string &out_plaintext) override {
        out_plaintext.clear();
        const std::string key_str(key);
        GErrorOpaque *err = nullptr;
        char *secret = lookup_fn_(&openxcloud_libsecret_schema(), nullptr, &err,
                                  "service", kDesktopKeychainService,
                                  "account", key_str.c_str(), nullptr);
        if (err) {
            err_free_fn_(err);
            if (secret) free_fn_(secret);
            return SecretStatus::Unavailable;
        }
        if (!secret) return SecretStatus::NotFound;
        out_plaintext.assign(secret);
        free_fn_(secret);
        return SecretStatus::Ok;
    }

    SecretStatus erase(std::string_view key) override {
        const std::string key_str(key);
        GErrorOpaque *err = nullptr;
        (void)clear_fn_(&openxcloud_libsecret_schema(), nullptr, &err,
                        "service", kDesktopKeychainService,
                        "account", key_str.c_str(), nullptr);
        if (err) {
            err_free_fn_(err);
            return SecretStatus::Unavailable;
        }
        return SecretStatus::Ok;
    }

private:
    SecretStoreFn store_fn_;
    SecretLookupFn lookup_fn_;
    SecretClearFn clear_fn_;
    SecretPasswordFreeFn free_fn_;
    GErrorFreeFn err_free_fn_;
};

std::unique_ptr<DesktopSecretBackend> try_open_libsecret_backend() {
    // Process-lifetime handle: intentionally never dlclose()'d to avoid GLib type registration races.
    static void *handle = ::dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
        LOGW("storage", "XC_DESKTOP_KEYCHAIN=1 requested but libsecret-1.so.0 unavailable; using 0600 file storage");
        return nullptr;
    }
    auto store_fn = reinterpret_cast<SecretStoreFn>(::dlsym(handle, "secret_password_store_sync"));
    auto lookup_fn = reinterpret_cast<SecretLookupFn>(::dlsym(handle, "secret_password_lookup_sync"));
    auto clear_fn = reinterpret_cast<SecretClearFn>(::dlsym(handle, "secret_password_clear_sync"));
    auto free_fn = reinterpret_cast<SecretPasswordFreeFn>(::dlsym(handle, "secret_password_free"));
    auto err_free_fn = reinterpret_cast<GErrorFreeFn>(::dlsym(handle, "g_error_free"));
    if (!store_fn || !lookup_fn || !clear_fn || !free_fn || !err_free_fn) {
        LOGW("storage", "libsecret-1.so.0 missing required symbols; using 0600 file storage");
        return nullptr;
    }
    return std::make_unique<LinuxLibsecretBackend>(store_fn, lookup_fn, clear_fn, free_fn,
                                                   err_free_fn);
}

#endif

}  // namespace

bool is_protected_secret_key(std::string_view key) {
    if (key == "tokens.json") return true;
    constexpr std::string_view kSuffix = "/tokens.json";
    return key.size() > kSuffix.size() &&
           key.substr(key.size() - kSuffix.size()) == kSuffix;
}

bool is_secret_envelope(std::string_view raw) {
    return raw.size() > kSecretEnvelopeHeader.size() &&
           raw.substr(0, kSecretEnvelopeHeader.size()) == kSecretEnvelopeHeader;
}

std::string encode_secret_envelope(std::string_view protected_bytes) {
    std::string out;
    out.reserve(kSecretEnvelopeHeader.size() + ((protected_bytes.size() + 2u) / 3u) * 4u + 1u);
    out.append(kSecretEnvelopeHeader);
    out.append(b64_encode(protected_bytes));
    out.push_back('\n');
    return out;
}

bool decode_secret_envelope(std::string_view raw, std::string &out_bytes) {
    out_bytes.clear();
    if (!is_secret_envelope(raw)) return false;
    return b64_decode(raw.substr(kSecretEnvelopeHeader.size()), out_bytes);
}

std::unique_ptr<DesktopSecretBackend> create_platform_secret_backend(bool keychain_opt_in) {
#if defined(_WIN32)
    (void)keychain_opt_in;
    return std::make_unique<WinDpapiSecretBackend>();
#elif defined(__APPLE__)
    // Ad-hoc signed macOS bundles change CDHash on every upgrade, which causes macOS Login
    // Keychain ACL prompts unless opted in via XC_DESKTOP_KEYCHAIN=1 (or Developer ID signed).
    if (!keychain_opt_in) return nullptr;
    return std::make_unique<MacKeychainSecretBackend>();
#else
    if (!keychain_opt_in) return nullptr;
    return try_open_libsecret_backend();
#endif
}

DesktopSecureStorage::DesktopSecureStorage(ports::StoragePort &inner,
                                           std::unique_ptr<DesktopSecretBackend> backend)
    : inner_(inner), backend_(std::move(backend)) {}

const char *DesktopSecureStorage::backend_name() const {
    return backend_ ? backend_->name() : "file-0600";
}

SecretBackendMode DesktopSecureStorage::backend_mode() const {
    return backend_ ? backend_->mode() : SecretBackendMode::None;
}

Result<std::optional<std::string>> DesktopSecureStorage::load(const std::string &key) {
    return load_bounded(key, kMaxDesktopSecretBytes);
}

Result<std::optional<std::string>> DesktopSecureStorage::load_bounded(const std::string &key,
                                                                      size_t max_bytes) {
    if (!backend_ || backend_->mode() == SecretBackendMode::None || !is_protected_secret_key(key)) {
        return inner_.load_bounded(key, max_bytes);
    }
    return load_protected(key, max_bytes);
}

Result<std::optional<std::string>> DesktopSecureStorage::load_protected(const std::string &key,
                                                                        size_t max_bytes) {
    const size_t limit = std::min(max_bytes, kMaxDesktopSecretBytes);

    if (backend_->mode() == SecretBackendMode::Envelope) {
        // Base64 + DPAPI overhead expands the stored file; allow bounded headroom on disk.
        const size_t disk_limit = kMaxDesktopSecretBytes * 2u;
        auto raw_res = inner_.load_bounded(key, disk_limit);
        if (!raw_res) return raw_res;
        if (!raw_res->has_value()) return std::optional<std::string>{};

        const std::string &raw = **raw_res;
        if (is_secret_envelope(raw)) {
            std::string protected_blob;
            if (!decode_secret_envelope(raw, protected_blob)) {
                LOGW("storage", "Malformed protected tokens envelope");
                return Result<std::optional<std::string>>::failure(
                    {"storage.decrypt_failed", "storage.decrypt_failed"});
            }
            std::string plaintext;
            const SecretStatus st = backend_->unprotect(protected_blob, plaintext);
            if (st != SecretStatus::Ok) {
                LOGW("storage", "Unable to unprotect tokens envelope via %s", backend_->name());
                return Result<std::optional<std::string>>::failure(
                    {"storage.decrypt_failed", "storage.decrypt_failed"});
            }
            if (plaintext.size() > limit) {
                return Result<std::optional<std::string>>::failure(
                    {"storage.too_large", "storage.too_large"});
            }
            return std::optional<std::string>{std::move(plaintext)};
        }

        // Plain legacy tokens.json: enforce requested bound and transparently migrate in place.
        if (raw.size() > limit) {
            return Result<std::optional<std::string>>::failure(
                {"storage.too_large", "storage.too_large"});
        }
        std::string protected_blob;
        if (backend_->protect(raw, protected_blob) == SecretStatus::Ok) {
            const auto migrated = inner_.save(key, encode_secret_envelope(protected_blob));
            if (migrated) {
                LOGI("storage", "Migrated legacy tokens into %s envelope", backend_->name());
            }
        }
        return std::optional<std::string>{raw};
    }

    // Keychain mode (macOS Keychain / Linux opt-in libsecret).
    std::string secret;
    const SecretStatus st = backend_->load(key, secret);
    if (st == SecretStatus::Ok) {
        if (secret.size() > limit) {
            return Result<std::optional<std::string>>::failure(
                {"storage.too_large", "storage.too_large"});
        }
        // Best-effort cleanup of any lingering plain file on disk.
        (void)inner_.remove(key);
        return std::optional<std::string>{std::move(secret)};
    }
    if (st == SecretStatus::NotFound) {
        auto legacy = inner_.load_bounded(key, limit);
        if (!legacy || !legacy->has_value()) return legacy;
        const std::string &plain = **legacy;
        if (backend_->store(key, plain) == SecretStatus::Ok) {
            (void)inner_.remove(key);
            keychain_writes_.fetch_add(1, std::memory_order_release);
            LOGI("storage", "Migrated legacy tokens into %s", backend_->name());
        }
        return legacy;
    }

    // Unavailable or transient OS keychain error: fall back cleanly to FileStorage.
    LOGW("storage", "OS keychain %s unavailable reading tokens; falling back to file storage",
         backend_->name());
    return inner_.load_bounded(key, limit);
}

Result<void> DesktopSecureStorage::save(const std::string &key, const std::string &value) {
    if (!backend_ || backend_->mode() == SecretBackendMode::None || !is_protected_secret_key(key)) {
        return inner_.save(key, value);
    }

    if (backend_->mode() == SecretBackendMode::Envelope) {
        std::string protected_blob;
        if (backend_->protect(value, protected_blob) == SecretStatus::Ok) {
            return inner_.save(key, encode_secret_envelope(protected_blob));
        }
        LOGW("storage", "OS protection %s unavailable saving tokens; falling back to file storage",
             backend_->name());
        return inner_.save(key, value);
    }

    // Keychain mode.
    if (backend_->store(key, value) == SecretStatus::Ok) {
        (void)inner_.remove(key);
        keychain_writes_.fetch_add(1, std::memory_order_release);
        return Result<void>{};
    }
    LOGW("storage", "OS keychain %s unavailable saving tokens; falling back to file storage",
         backend_->name());
    return inner_.save(key, value);
}

Result<void> DesktopSecureStorage::remove(const std::string &key) {
    if (backend_ && backend_->mode() == SecretBackendMode::Keychain && is_protected_secret_key(key)) {
        if (backend_->erase(key) == SecretStatus::Ok) {
            keychain_writes_.fetch_add(1, std::memory_order_release);
        }
    }
    return inner_.remove(key);
}

std::string DesktopSecureStorage::cache_path(const std::string &key) {
    return inner_.cache_path(key);
}

uint64_t DesktopSecureStorage::write_generation() const {
    return keychain_writes_.load(std::memory_order_acquire);
}

}  // namespace xs::desktop
