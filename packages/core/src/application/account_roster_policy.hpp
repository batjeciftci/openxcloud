// Pure C++17 household account roster validation, slugging, deduplication, scoped key derivation,
// and Profile overlay row/navigation policy. Zero SDL, JSON, or OS headers.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "domain/account_roster.hpp"
#include "domain/input.hpp"

namespace xs::application {

inline constexpr size_t kMaxAccountIdLength = 32;
inline constexpr int kProfileMaxVisibleSwitchAccounts = 4;

namespace account_detail {

inline char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool is_ascii_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

inline bool equals_icase_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    }
    return true;
}

inline bool id_exists_icase(const AccountRoster &roster, std::string_view candidate) {
    for (const auto &acct : roster.accounts) {
        if (equals_icase_ascii(acct.id, candidate)) return true;
    }
    return false;
}

}  // namespace account_detail

// Strict filesystem-safe account ID: 1..32 ASCII chars from [a-zA-Z0-9_-].
// Rejects '.', '..', '/', '\\', whitespace, control chars, and non-ASCII bytes.
inline bool is_valid_account_id(std::string_view id) {
    if (id.empty() || id.size() > kMaxAccountIdLength) return false;
    for (char c : id) {
        if (!account_detail::is_ascii_alnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

// Strict relative key validation: rejects empty keys, absolute paths, backslashes, NUL bytes,
// empty segments ('//'), and '.' / '..' traversal segments.
inline bool is_safe_relative_storage_key(std::string_view key) {
    if (key.empty() || key.front() == '/' || key.back() == '/') return false;
    size_t seg_start = 0;
    for (size_t i = 0; i <= key.size(); ++i) {
        const bool at_sep = (i == key.size()) || (key[i] == '/');
        if (!at_sep) {
            const unsigned char ch = static_cast<unsigned char>(key[i]);
            if (ch == 0 || ch == '\\') return false;
            continue;
        }
        const std::string_view seg = key.substr(seg_start, i - seg_start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        seg_start = i + 1;
    }
    return true;
}

// Builds a validated per-account storage key "accounts/<id>/<relative_key>", or empty on invalid input.
inline std::string account_storage_key(std::string_view account_id, std::string_view relative_key) {
    if (!is_valid_account_id(account_id) || !is_safe_relative_storage_key(relative_key)) return {};
    std::string out;
    out.reserve(10 + account_id.size() + relative_key.size());
    out.append("accounts/");
    out.append(account_id.data(), account_id.size());
    out.push_back('/');
    out.append(relative_key.data(), relative_key.size());
    return out;
}

// Generates a deterministic filesystem-safe account ID from a gamertag with collision suffixes
// ("-2", "-3", ...) or fallback "account-N" when the gamertag has no ASCII slug characters.
inline std::string make_account_id_for_gamertag(std::string_view gamertag, const AccountRoster &existing) {
    constexpr size_t kBaseMaxLen = 24;
    std::string base;
    base.reserve(std::min(gamertag.size(), kBaseMaxLen));
    bool prev_dash = false;
    for (char c : gamertag) {
        if (account_detail::is_ascii_alnum(c)) {
            if (base.size() >= kBaseMaxLen) break;
            base.push_back(account_detail::ascii_lower(c));
            prev_dash = false;
        } else if (!base.empty() && !prev_dash && base.size() < kBaseMaxLen) {
            base.push_back('-');
            prev_dash = true;
        }
    }
    while (!base.empty() && base.back() == '-') base.pop_back();

    if (base.empty()) {
        for (size_t n = 1; n <= 9999; ++n) {
            const std::string candidate = "account-" + std::to_string(n);
            if (is_valid_account_id(candidate) && !account_detail::id_exists_icase(existing, candidate)) {
                return candidate;
            }
        }
        return "account-1";
    }

    if (is_valid_account_id(base) && !account_detail::id_exists_icase(existing, base)) {
        return base;
    }

    for (size_t n = 2; n <= 9999; ++n) {
        const std::string suffix = "-" + std::to_string(n);
        const size_t max_prefix = kMaxAccountIdLength > suffix.size() ? kMaxAccountIdLength - suffix.size() : 0;
        std::string prefix = base.substr(0, std::min(base.size(), max_prefix));
        while (!prefix.empty() && prefix.back() == '-') prefix.pop_back();
        const std::string candidate = (prefix.empty() ? std::string("account") : prefix) + suffix;
        if (is_valid_account_id(candidate) && !account_detail::id_exists_icase(existing, candidate)) {
            return candidate;
        }
    }
    return "account-1";
}

inline const SavedAccount *find_account_by_id(const AccountRoster &roster, std::string_view id) {
    for (const auto &acct : roster.accounts) {
        if (acct.id == id) return &acct;
    }
    return nullptr;
}

inline const SavedAccount *find_account_by_gamertag(const AccountRoster &roster, std::string_view gamertag) {
    if (gamertag.empty()) return nullptr;
    for (const auto &acct : roster.accounts) {
        if (!acct.gamertag.empty() && account_detail::equals_icase_ascii(acct.gamertag, gamertag)) {
            return &acct;
        }
    }
    return nullptr;
}

inline const SavedAccount *active_account(const AccountRoster &roster) {
    return find_account_by_id(roster, roster.active_id);
}

// Inserts or updates an account in the roster and sets active_id.
// Deduplicates by case-insensitive gamertag when non-empty so re-signing into an already saved
// account updates its existing slot instead of creating a duplicate. Enforces kMaxSavedAccounts.
// Returns the canonical account ID on success, or empty string if rejected (invalid ID or full).
inline std::string upsert_account(AccountRoster &roster, const SavedAccount &acct) {
    if (!is_valid_account_id(acct.id)) return {};

    // Prefer case-insensitive gamertag match when gamertag is known.
    if (!acct.gamertag.empty()) {
        for (size_t i = 0; i < roster.accounts.size(); ++i) {
            if (!roster.accounts[i].gamertag.empty() &&
                account_detail::equals_icase_ascii(roster.accounts[i].gamertag, acct.gamertag)) {
                roster.accounts[i].gamertag = acct.gamertag;
                if (!acct.display_name.empty()) roster.accounts[i].display_name = acct.display_name;
                roster.accounts[i].last_used_s = acct.last_used_s;
                const std::string canonical_id = roster.accounts[i].id;
                if (acct.id != canonical_id) {
                    roster.accounts.erase(
                        std::remove_if(roster.accounts.begin(), roster.accounts.end(),
                                       [&](const SavedAccount &entry) { return entry.id == acct.id; }),
                        roster.accounts.end());
                }
                roster.active_id = canonical_id;
                return canonical_id;
            }
        }
    }

    // Next match by exact account ID.
    for (auto &existing : roster.accounts) {
        if (existing.id == acct.id) {
            if (!acct.gamertag.empty()) existing.gamertag = acct.gamertag;
            if (!acct.display_name.empty()) existing.display_name = acct.display_name;
            existing.last_used_s = acct.last_used_s;
            roster.active_id = existing.id;
            return existing.id;
        }
    }

    if (roster.accounts.size() >= kMaxSavedAccounts) return {};
    roster.accounts.push_back(acct);
    roster.active_id = acct.id;
    return acct.id;
}

// Removes matching account by ID. If it was active (or active_id is missing), promotes the most
// recently used remaining account, or clears active_id when the roster becomes empty.
inline bool remove_account(AccountRoster &roster, std::string_view id) {
    auto it = std::find_if(roster.accounts.begin(), roster.accounts.end(),
                           [&](const SavedAccount &entry) { return entry.id == id; });
    if (it == roster.accounts.end()) return false;
    roster.accounts.erase(it);

    if (roster.active_id == id || find_account_by_id(roster, roster.active_id) == nullptr) {
        if (roster.accounts.empty()) {
            roster.active_id.clear();
        } else {
            size_t best = 0;
            for (size_t i = 1; i < roster.accounts.size(); ++i) {
                if (roster.accounts[i].last_used_s > roster.accounts[best].last_used_s) {
                    best = i;
                }
            }
            roster.active_id = roster.accounts[best].id;
        }
    }
    return true;
}

// Returns saved accounts other than active_id, sorted most recently used first.
inline std::vector<SavedAccount> other_accounts_sorted(const AccountRoster &roster) {
    std::vector<SavedAccount> out;
    out.reserve(roster.accounts.size());
    for (const auto &acct : roster.accounts) {
        if (acct.id != roster.active_id) out.push_back(acct);
    }
    std::stable_sort(out.begin(), out.end(), [](const SavedAccount &a, const SavedAccount &b) {
        return a.last_used_s > b.last_used_s;
    });
    return out;
}

// Returns the fallback account ID that Back/Cancel on SignIn/Error can restore after a failed or
// rejected account switch, or empty string when no other valid saved account is available.
inline std::string recoverable_switch_account_id(const AccountRoster &roster,
                                                 std::string_view prev_account_id,
                                                 std::string_view current_account_id) {
    if (!is_valid_account_id(prev_account_id)) return {};
    if (prev_account_id == current_account_id) return {};
    if (find_account_by_id(roster, prev_account_id) == nullptr) return {};
    return std::string(prev_account_id);
}

// True when Screen::SignIn should expose a Cancel / "Press Back to return" path instead of quitting.
inline bool can_cancel_signin_screen(bool add_account_active, const AccountRoster &roster,
                                     std::string_view switch_prev_account_id,
                                     std::string_view current_account_id) {
    return add_account_active ||
           !recoverable_switch_account_id(roster, switch_prev_account_id, current_account_id).empty();
}

// ---- Profile Overlay Row & Navigation Policy (shared by UI draw, D-pad nav, pointer & tests) -

enum class ProfileRowKind {
    SwitchAccount,
    AddAccount,
    Consoles,
    Controllers,
    Settings,
    Search,
    SignOut
};

struct ProfileRowItem {
    ProfileRowKind kind = ProfileRowKind::Consoles;
    int account_index = -1;  // 0-based index into other_accounts when kind == SwitchAccount
};

struct ProfileSwitchWindow {
    int start = 0;
    int end = 0;
};

enum class ProfileNavOutcome {
    None,
    CloseProfile,
    Activate
};

inline std::vector<ProfileRowItem> build_profile_rows(size_t other_account_count,
                                                      bool can_add_account = true) {
    std::vector<ProfileRowItem> rows;
    rows.reserve(other_account_count + 6u);
    for (size_t i = 0; i < other_account_count; ++i) {
        rows.push_back({ProfileRowKind::SwitchAccount, static_cast<int>(i)});
    }
    if (can_add_account) {
        rows.push_back({ProfileRowKind::AddAccount, -1});
    }
    rows.push_back({ProfileRowKind::Consoles, -1});
    rows.push_back({ProfileRowKind::Controllers, -1});
    rows.push_back({ProfileRowKind::Settings, -1});
    rows.push_back({ProfileRowKind::Search, -1});
    rows.push_back({ProfileRowKind::SignOut, -1});
    return rows;
}

// Computes the visible scroll window [start, end) of switchable household accounts in the
// Profile sheet so up to kMaxSavedAccounts - 1 saved accounts never overflow the panel.
inline ProfileSwitchWindow profile_switch_account_window(int focus, int scroll, int other_count,
                                                         int max_visible = kProfileMaxVisibleSwitchAccounts) {
    ProfileSwitchWindow w;
    if (other_count <= 0 || max_visible <= 0) return w;
    const int vis = std::min(other_count, max_visible);
    const int max_scroll = std::max(0, other_count - vis);
    int s = std::clamp(scroll, 0, max_scroll);
    if (focus >= 0 && focus < other_count) {
        if (focus < s) s = focus;
        else if (focus >= s + vis) s = focus - vis + 1;
    }
    w.start = std::clamp(s, 0, max_scroll);
    w.end = std::min(other_count, w.start + vis);
    return w;
}

inline ProfileNavOutcome step_profile_navigation(int &focus, int &account_scroll, size_t other_account_count,
                                                 bool can_add_account, UiAction action,
                                                 int max_visible = kProfileMaxVisibleSwitchAccounts) {
    if (action == UiAction::Back || action == UiAction::Exit || action == UiAction::Left) {
        return ProfileNavOutcome::CloseProfile;
    }
    const auto rows = build_profile_rows(other_account_count, can_add_account);
    const int count = static_cast<int>(rows.size());
    if (count <= 0) return ProfileNavOutcome::None;
    focus = std::clamp(focus, 0, count - 1);
    if (action == UiAction::Up) {
        if (focus > 0) focus--;
    } else if (action == UiAction::Down) {
        if (focus + 1 < count) focus++;
    } else if (action == UiAction::Confirm) {
        return ProfileNavOutcome::Activate;
    }
    const auto win = profile_switch_account_window(focus, account_scroll,
                                                   static_cast<int>(other_account_count), max_visible);
    account_scroll = win.start;
    return ProfileNavOutcome::None;
}

// Returns the row index in build_profile_rows(...) matching a fixed action or switch-account index.
inline int find_profile_row_index(const std::vector<ProfileRowItem> &rows, ProfileRowKind kind,
                                  int account_index = -1) {
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        if (rows[static_cast<size_t>(i)].kind == kind &&
            (kind != ProfileRowKind::SwitchAccount ||
             rows[static_cast<size_t>(i)].account_index == account_index)) {
            return i;
        }
    }
    return -1;
}

}  // namespace xs::application
