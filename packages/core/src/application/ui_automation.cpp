#include "application/ui_automation.hpp"

#include <algorithm>

namespace xs::application {
namespace {

Result<UiAct> fail(const char *code) { return Result<UiAct>::failure({code, code}); }

}  // namespace

std::optional<int> tab_index(const std::string &value) {
    if (value == "cloud") return 0;
    if (value == "consoles") return 1;
    if (value == "settings") return 2;
    if (value == "library") return 3;
    return std::nullopt;
}

std::optional<int> filter_index(const std::string &value) {
    if (value == "recent") return 0;
    if (value == "all") return 1;
    if (value == "game_pass") return 2;
    if (value == "cloud" || value == "cloud_gaming" || value == "cloud_playable") return 3;
    if (value == "free_to_play") return 4;
    if (value == "owned") return 5;
    if (value == "favorites") return 6;
    if (value == "sort") return 7;
    return std::nullopt;
}

std::string ui_act_name(UiActKind kind) {
    switch (kind) {
        case UiActKind::Up: return "up";
        case UiActKind::Down: return "down";
        case UiActKind::Left: return "left";
        case UiActKind::Right: return "right";
        case UiActKind::Confirm: return "confirm";
        case UiActKind::Back: return "back";
        case UiActKind::Exit: return "exit";
        case UiActKind::Menu: return "menu";
        case UiActKind::PageUp: return "page_up";
        case UiActKind::PageDown: return "page_down";
        case UiActKind::Tab: return "tab";
        case UiActKind::Filter: return "filter";
        case UiActKind::PointerMove: return "pointer_move";
        case UiActKind::PointerClick: return "pointer_click";
    }
    return "unknown";
}

bool is_remote_action(UiActKind kind) {
    switch (kind) {
        case UiActKind::Tab:
        case UiActKind::Filter:
        case UiActKind::PointerMove:
        case UiActKind::PointerClick:
            return false;
        default:
            return true;
    }
}

UiAction to_ui_action(UiActKind kind) {
    switch (kind) {
        case UiActKind::Up: return UiAction::Up;
        case UiActKind::Down: return UiAction::Down;
        case UiActKind::Left: return UiAction::Left;
        case UiActKind::Right: return UiAction::Right;
        case UiActKind::Confirm: return UiAction::Confirm;
        case UiActKind::Back: return UiAction::Back;
        case UiActKind::Exit: return UiAction::Exit;
        case UiActKind::Menu: return UiAction::Menu;
        case UiActKind::PageUp: return UiAction::PageUp;
        case UiActKind::PageDown: return UiAction::PageDown;
        default: return UiAction::None;
    }
}

Result<UiAct> validate_ui_act(const UiActInput &input) {
    UiAct act;
    if (input.action == "up") act.kind = UiActKind::Up;
    else if (input.action == "down") act.kind = UiActKind::Down;
    else if (input.action == "left") act.kind = UiActKind::Left;
    else if (input.action == "right") act.kind = UiActKind::Right;
    else if (input.action == "confirm") act.kind = UiActKind::Confirm;
    else if (input.action == "back") act.kind = UiActKind::Back;
    else if (input.action == "exit") act.kind = UiActKind::Exit;
    else if (input.action == "menu") act.kind = UiActKind::Menu;
    else if (input.action == "page_up") act.kind = UiActKind::PageUp;
    else if (input.action == "page_down") act.kind = UiActKind::PageDown;
    else if (input.action == "tab") act.kind = UiActKind::Tab;
    else if (input.action == "filter") act.kind = UiActKind::Filter;
    else if (input.action == "pointer_move") act.kind = UiActKind::PointerMove;
    else if (input.action == "pointer_click") act.kind = UiActKind::PointerClick;
    else return fail("diag.invalid_action");

    if (!is_remote_action(act.kind)) {
        if (act.kind == UiActKind::Tab || act.kind == UiActKind::Filter) {
            if (!input.has_value) return fail("diag.missing_value");
            if (input.has_x || input.has_y) return fail("diag.unexpected_field");
            act.value = input.value;
            if (act.kind == UiActKind::Tab) {
                auto idx = tab_index(input.value);
                if (!idx) return fail("diag.invalid_value");
                act.index = *idx;
            } else {
                auto idx = filter_index(input.value);
                if (!idx) return fail("diag.invalid_value");
                act.index = *idx;
            }
            return act;
        }
        if (input.has_value) return fail("diag.unexpected_field");
        if (!input.has_x || !input.has_y) return fail("diag.missing_coordinates");
        if (input.x < 0 || input.x >= kAutomationCanvasWidth || input.y < 0 || input.y >= kAutomationCanvasHeight)
            return fail("diag.out_of_bounds");
        act.x = input.x;
        act.y = input.y;
        return act;
    }

    if (input.has_value || input.has_x || input.has_y) return fail("diag.unexpected_field");
    return act;
}

int64_t clamp_lease_ttl_ms(int64_t ttl_ms) {
    return std::clamp(ttl_ms, kLeaseMinTtlMs, kLeaseMaxTtlMs);
}

bool DriverLease::active(int64_t now_ms) const { return !token_.empty() && now_ms < expires_at_ms_; }

bool DriverLease::acquire(const std::string &owner, const std::string &token, int64_t now_ms, int64_t ttl_ms) {
    if (owner.empty() || token.empty()) return false;
    if (active(now_ms) && token_ != token) return false;
    owner_ = owner;
    token_ = token;
    expires_at_ms_ = now_ms + clamp_lease_ttl_ms(ttl_ms);
    return true;
}

bool DriverLease::validate(const std::string &token, int64_t now_ms) const {
    return active(now_ms) && token_ == token;
}

bool DriverLease::touch(const std::string &token, int64_t now_ms, int64_t ttl_ms) {
    if (!validate(token, now_ms)) return false;
    expires_at_ms_ = now_ms + clamp_lease_ttl_ms(ttl_ms);
    return true;
}

void DriverLease::release(const std::string &token) {
    if (!token_.empty() && token_ == token) clear();
}

void DriverLease::clear() {
    owner_.clear();
    token_.clear();
    expires_at_ms_ = 0;
}

bool ActionRateLimiter::allow(int64_t now_ms) {
    if (interval_ms_ <= 0 || !has_last_) {
        has_last_ = true;
        last_ms_ = now_ms;
        return true;
    }
    int64_t elapsed = now_ms - last_ms_;
    if (elapsed < 0 || elapsed < interval_ms_) return false;
    last_ms_ = now_ms;
    return true;
}

int64_t ActionRateLimiter::retry_after_ms(int64_t now_ms) const {
    if (interval_ms_ <= 0 || !has_last_) return 0;
    int64_t elapsed = now_ms - last_ms_;
    if (elapsed < 0 || elapsed >= interval_ms_) return 0;
    return interval_ms_ - elapsed;
}

void ActionRateLimiter::reset() {
    has_last_ = false;
    last_ms_ = 0;
}

}  // namespace xs::application
