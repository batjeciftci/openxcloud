// Pure semantic UI automation validation, action mapping and dev-bridge gating.
// No sockets, clocks or platform state here; the local adapter supplies monotonic timestamps.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "domain/errors.hpp"
#include "domain/input.hpp"

namespace xs::application {

constexpr int kAutomationCanvasWidth = 1920;
constexpr int kAutomationCanvasHeight = 1080;
constexpr int64_t kActionMinIntervalMs = 120;
constexpr int64_t kLeaseDefaultTtlMs = 30000;
constexpr int64_t kLeaseMinTtlMs = 1000;
constexpr int64_t kLeaseMaxTtlMs = 300000;

enum class UiActKind {
    Up,
    Down,
    Left,
    Right,
    Confirm,
    Back,
    Exit,
    Menu,
    PageUp,
    PageDown,
    Tab,
    Filter,
    PointerMove,
    PointerClick,
};

struct UiAct {
    UiActKind kind = UiActKind::Back;
    std::string value;  // tab/filter target
    int index = -1;     // tab 0..3 (cloud/consoles/settings/library), filter 0..5
    int x = 0, y = 0;   // logical canvas coordinates for pointer actions
};

// Raw request fields; presence flags let validation reject fields that do not apply.
struct UiActInput {
    std::string action;
    bool has_value = false;
    std::string value;
    bool has_x = false;
    bool has_y = false;
    int x = 0, y = 0;
};

// Strict allow-list validation for dev-gated semantic actions.
Result<UiAct> validate_ui_act(const UiActInput &input);

std::string ui_act_name(UiActKind kind);
bool is_remote_action(UiActKind kind);
UiAction to_ui_action(UiActKind kind);
std::optional<int> tab_index(const std::string &value);
std::optional<int> filter_index(const std::string &value);
int64_t clamp_lease_ttl_ms(int64_t ttl_ms);

// One automation driver at a time; leases expire so a crashed worker cannot lock the TV.
class DriverLease {
public:
    bool acquire(const std::string &owner, const std::string &token, int64_t now_ms,
                 int64_t ttl_ms = kLeaseDefaultTtlMs);
    bool validate(const std::string &token, int64_t now_ms) const;
    bool touch(const std::string &token, int64_t now_ms, int64_t ttl_ms = kLeaseDefaultTtlMs);
    void release(const std::string &token);
    bool active(int64_t now_ms) const;
    void clear();
    std::string owner() const { return owner_; }
    int64_t expires_at_ms() const { return expires_at_ms_; }

private:
    std::string owner_;
    std::string token_;
    int64_t expires_at_ms_ = 0;
};

// Monotonic action pacing shared by all connected workers.
class ActionRateLimiter {
public:
    explicit ActionRateLimiter(int64_t min_interval_ms = kActionMinIntervalMs)
        : interval_ms_(min_interval_ms < 0 ? 0 : min_interval_ms) {}
    bool allow(int64_t now_ms);
    int64_t retry_after_ms(int64_t now_ms) const;
    void reset();

private:
    int64_t interval_ms_;
    int64_t last_ms_ = 0;
    bool has_last_ = false;
};

}  // namespace xs::application
