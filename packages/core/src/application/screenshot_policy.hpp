// Pure screenshot refusal policy for screens and modals that expose auth codes, PINs,
// LAN addresses, raw logs, or unmasked account chips. Zero SDL, OS or platform headers.
#pragma once

namespace xs::application {

struct ScreenshotRefusalInput {
    bool is_sign_in = false;
    bool is_pair = false;
    bool is_shell_account_screen = false;
    bool log_overlay_visible = false;
    bool companion_tv_pair_open = false;
    bool companion_tv_approval_open = false;
    bool companion_cast_open = false;
    bool google_cast_open = false;
};

// Returns a non-null refusal message when capture must be blocked, or nullptr when allowed.
inline const char *screenshot_refusal_reason(const ScreenshotRefusalInput &in, bool full_capture) {
    if (in.is_sign_in) {
        return "sign-in screen contains a device code/QR and is not capturable; use sanitized state/logs";
    }
    if (in.companion_tv_pair_open) {
        return "companion pairing modal shows a pairing PIN/QR and LAN IP and is not capturable; "
               "use sanitized state/logs";
    }
    if (in.companion_tv_approval_open) {
        return "companion approval modal shows a pairing match code and device name and is not capturable; "
               "use sanitized state/logs";
    }
    if (in.companion_cast_open) {
        return "cast modal shows LAN IP addresses and pairing controls and is not capturable; "
               "use sanitized state/logs";
    }
    if (in.google_cast_open) {
        return "Google Cast picker shows LAN IP addresses of nearby devices and is not capturable; "
               "use sanitized state/logs";
    }
    if (in.is_pair) {
        return "pairing screen shows controller device addresses; use sanitized state/logs instead";
    }
    if (in.log_overlay_visible) {
        return full_capture
                   ? "log overlay is visible and raw debug logs may contain private endpoints; "
                     "disable the log overlay"
                   : "log overlay is visible and raw debug logs may contain private endpoints; "
                     "use the sanitized logs command or disable the log overlay";
    }
    if (full_capture && in.is_shell_account_screen) {
        return "This screen shows the account avatar; use UI readback (account chip masked) "
               "or capture Streaming";
    }
    return nullptr;
}

}  // namespace xs::application
