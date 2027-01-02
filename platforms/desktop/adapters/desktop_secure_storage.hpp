// Optional Desktop OS credential store / keychain StoragePort wrapper (Windows DPAPI,
// macOS Security.framework Keychain, Linux opt-in libsecret via XC_DESKTOP_KEYCHAIN=1).
// Protects tokens.json (and accounts/<id>/tokens.json), transparently migrates plain legacy
// token files, and fails safely back to atomic FileStorage whenever the OS store is unavailable.
// Pure C++17 header: zero OS headers; host-testable with fake backends.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "ports/storage_port.hpp"

namespace xs::desktop {

inline constexpr std::string_view kSecretEnvelopeHeader = "OXCSEC1\n";
inline constexpr const char *kDesktopKeychainService = "io.github.batjeciftci.openxcloud";
inline constexpr size_t kMaxDesktopSecretBytes = 1024u * 1024u;

// Returns true for token credential keys ("tokens.json" and "accounts/<id>/tokens.json").
bool is_protected_secret_key(std::string_view key);

// Pure versioned envelope helpers ("OXCSEC1\n" + standard base64 of protected bytes).
bool is_secret_envelope(std::string_view raw);
std::string encode_secret_envelope(std::string_view protected_bytes);
bool decode_secret_envelope(std::string_view raw, std::string &out_bytes);

enum class SecretBackendMode : uint8_t {
    None = 0,      // Pass-through to FileStorage
    Envelope = 1,  // Encrypt/decrypt blob stored inside FileStorage (e.g. Win32 DPAPI)
    Keychain = 2,  // External OS credential store (e.g. macOS Keychain, Linux opt-in libsecret)
};

enum class SecretStatus : uint8_t {
    Ok = 0,
    NotFound = 1,
    Unavailable = 2,  // OS store locked, headless, or missing runtime library -> fallback to FileStorage
    Error = 3,
};

class DesktopSecretBackend {
public:
    virtual ~DesktopSecretBackend() = default;
    virtual SecretBackendMode mode() const = 0;
    virtual const char *name() const = 0;

    // Envelope-mode operations (Windows DPAPI).
    virtual SecretStatus protect(std::string_view plaintext, std::string &out_protected) {
        (void)plaintext;
        (void)out_protected;
        return SecretStatus::Unavailable;
    }
    virtual SecretStatus unprotect(std::string_view protected_bytes, std::string &out_plaintext) {
        (void)protected_bytes;
        (void)out_plaintext;
        return SecretStatus::Unavailable;
    }

    // Keychain-mode operations (macOS Keychain, Linux opt-in libsecret).
    virtual SecretStatus store(std::string_view key, std::string_view plaintext) {
        (void)key;
        (void)plaintext;
        return SecretStatus::Unavailable;
    }
    virtual SecretStatus load(std::string_view key, std::string &out_plaintext) {
        (void)key;
        (void)out_plaintext;
        return SecretStatus::Unavailable;
    }
    virtual SecretStatus erase(std::string_view key) {
        (void)key;
        return SecretStatus::Unavailable;
    }
};

// Creates the OS-native credential backend for the current desktop OS:
// - Windows: Win32 DPAPI (user-scoped envelope encryption)
// - macOS: opt-in Security.framework Keychain when keychain_opt_in (XC_DESKTOP_KEYCHAIN=1)
//   is set (avoids ad-hoc signature upgrade prompts until Developer ID signing is enabled)
// - Linux: nullptr by default (0600 atomic FileStorage); dlopen libsecret-1.so.0 if keychain_opt_in
std::unique_ptr<DesktopSecretBackend> create_platform_secret_backend(bool keychain_opt_in);

class DesktopSecureStorage : public ports::StoragePort {
public:
    DesktopSecureStorage(ports::StoragePort &inner,
                         std::unique_ptr<DesktopSecretBackend> backend);

    Result<std::optional<std::string>> load(const std::string &key) override;
    Result<std::optional<std::string>> load_bounded(const std::string &key,
                                                    size_t max_bytes) override;
    Result<void> save(const std::string &key, const std::string &value) override;
    Result<void> remove(const std::string &key) override;
    std::string cache_path(const std::string &key) override;
    uint64_t write_generation() const;

    const char *backend_name() const;
    SecretBackendMode backend_mode() const;

private:
    Result<std::optional<std::string>> load_protected(const std::string &key, size_t max_bytes);

    ports::StoragePort &inner_;
    std::unique_ptr<DesktopSecretBackend> backend_;
    std::atomic<uint64_t> keychain_writes_{0};
};

}  // namespace xs::desktop
