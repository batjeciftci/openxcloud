#include "adapters/tizen_platform_info.hpp"

#include <cstddef>

namespace xs::tizen {

namespace {
bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool parse_int(std::string_view text, size_t &pos, int &out) {
    int value = 0;
    bool any = false;
    while (pos < text.size() && is_digit(text[pos])) {
        const int digit = text[pos] - '0';
        if (value > 100000) return false;
        value = value * 10 + digit;
        any = true;
        ++pos;
    }
    out = value;
    return any;
}
}  // namespace

bool parse_tizen_version(std::string_view text, TizenVersion &version) {
    size_t pos = 0;
    while (pos < text.size() && !is_digit(text[pos])) ++pos;
    int major = 0;
    if (!parse_int(text, pos, major)) return false;
    if (pos >= text.size() || text[pos] != '.') return false;
    ++pos;
    int minor = 0;
    if (!parse_int(text, pos, minor)) return false;
    if (major <= 0) return false;
    version = TizenVersion{major, minor};
    return true;
}

bool tizen_version_at_least(const TizenVersion &version, int major, int minor) {
    return version.major > major || (version.major == major && version.minor >= minor);
}

bool tizen_version_supported(const TizenVersion &version) { return tizen_version_at_least(version, 5, 5); }

bool tizen_supports_1440p_emss(const TizenVersion &version) { return tizen_version_at_least(version, 6, 0); }

ports::PlatformCapabilities tizen_capabilities(const TizenVersion &version) {
    ports::PlatformCapabilities caps;
    const bool supported = tizen_version_supported(version);
    caps.modern_decoder = supported;
    caps.supports_fluid_motion = supported;
    caps.supports_rumble = supported;
    caps.exclusive_gamepad_hint = tizen_version_at_least(version, 6, 5);
    caps.in_app_bluetooth_pairing = false;
    caps.list_paired_bluetooth = false;
    caps.supports_remote_exit_menu = true;
    // Phase 1 gated off pending physical Samsung TV firewall/inbound-socket verification.
    caps.supports_companion_receiver = false;
    caps.supports_companion_sender = false;
    caps.form_factor = ports::FormFactor::Tv;
    caps.has_touchscreen = false;
    return caps;
}

ports::PlatformCapabilities parse_tizen_capabilities(std::string_view version_text) {
    TizenVersion version;
    if (!parse_tizen_version(version_text, version)) version = TizenVersion{5, 5};
    return tizen_capabilities(version);
}

}  // namespace xs::tizen
