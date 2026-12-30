// Pure domain feature flags for opt-in and experimental capabilities.
// Pure C++17: no OS, SDL, JSON, thread, chrono, atomic, or wire headers.
#pragma once

namespace xs {

struct FeatureFlags {
    bool google_cast = false;
};

constexpr FeatureFlags default_feature_flags() {
    return FeatureFlags{};
}

constexpr bool is_google_cast_enabled(bool compiled_in, bool platform_supported,
                                      const FeatureFlags &flags) {
    return compiled_in && platform_supported && flags.google_cast;
}

}  // namespace xs
