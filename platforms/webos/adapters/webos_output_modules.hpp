// Pure webOS SS4S output-module INI parsing, version matching, selection policy, and
// active-module backend guards. Host-testable without SS4S or webOS runtime libraries.
#pragma once

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xs::webos {

struct OutputModule {
    std::string id;
    std::string group;
    std::string os_version;
    std::vector<std::string> conflicts;
    bool audio = false;
    bool video = false;
    int weight = 0;
};

inline std::vector<int> version_parts(std::string_view v) {
    std::vector<int> out;
    size_t i = 0;
    while (i < v.size()) {
        int part = 0;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9') {
            part = part * 10 + (v[i] - '0');
            ++i;
        }
        out.push_back(part);
        size_t dot = v.find('.', i);
        if (dot == std::string_view::npos) break;
        i = dot + 1;
    }
    return out;
}

// Does `version` satisfy a constraint list such as ">=3.5.0,<5" or "=4" (ss4s_modules.ini)?
// "=" compares only the parts given ("=4" is any 4.x); the others pad the shorter side with zeros.
inline bool version_matches(const std::vector<int> &version, std::string_view constraints) {
    size_t start = 0;
    while (start <= constraints.size()) {
        size_t end = constraints.find(',', start);
        std::string c(constraints.substr(
            start, end == std::string_view::npos ? std::string_view::npos : end - start));
        start = end == std::string_view::npos ? constraints.size() + 1 : end + 1;
        c.erase(std::remove(c.begin(), c.end(), ' '), c.end());
        if (c.empty()) continue;
        std::string op;
        while (!c.empty() && std::strchr("<>=", c[0])) {
            op += c[0];
            c.erase(0, 1);
        }
        std::vector<int> want = version_parts(c);
        int cmp = 0;
        size_t len = op == "=" ? want.size() : std::max(want.size(), version.size());
        for (size_t i = 0; i < len && cmp == 0; i++) {
            int a = i < version.size() ? version[i] : 0;
            int b = i < want.size() ? want[i] : 0;
            cmp = (a > b) - (a < b);
        }
        bool ok = op == ">="   ? cmp >= 0
                  : op == "<=" ? cmp <= 0
                  : op == ">"  ? cmp > 0
                  : op == "<"  ? cmp < 0
                               : cmp == 0;
        if (!ok) return false;
    }
    return true;
}

inline std::vector<OutputModule> parse_module_list(std::string_view ini_text) {
    auto trim = [](std::string_view sv) -> std::string {
        const size_t first = sv.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) return {};
        const size_t last = sv.find_last_not_of(" \t\r");
        return std::string(sv.substr(first, last - first + 1));
    };

    std::vector<OutputModule> out;
    std::istringstream f{std::string(ini_text)};
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            const size_t close = line.find(']');
            if (close == std::string::npos || close <= 1) continue;
            out.push_back({});
            out.back().id = trim(std::string_view(line).substr(1, close - 1));
            continue;
        }
        const size_t eq = line.find('=');
        if (out.empty() || eq == std::string::npos) continue;
        const std::string key = trim(std::string_view(line).substr(0, eq));
        const std::string val = trim(std::string_view(line).substr(eq + 1));
        OutputModule &m = out.back();
        if (key == "audio") m.audio = val == "true";
        else if (key == "video") m.video = val == "true";
        else if (key == "weight") m.weight = std::atoi(val.c_str());
        else if (key == "group") m.group = val;
        else if (key == "os_version") m.os_version = val;
        else if (key == "conflicts") {
            std::istringstream ss(val);
            for (std::string c; std::getline(ss, c, ',');) {
                std::string trimmed = trim(c);
                if (!trimmed.empty()) m.conflicts.push_back(std::move(trimmed));
            }
        }
    }
    return out;
}

// Select the heaviest compatible video module that passes `check_fn(id, true)`, then for audio
// prefer the same module if it passes `check_fn(id, false)`, otherwise the heaviest non-conflicting
// audio module that passes. Never force a module that failed its compatibility check (on webOS 4
// k5lp/k3lp TVs without /dev/rtkmem, SS4S_ModuleCheck rejects ndl-webos4 and lgnc audio to avoid
// SIGSEGV inside libkadaptor delete_flow).
template <typename CheckFn>
inline std::pair<std::string, std::string> select_output_modules(std::vector<OutputModule> mods,
                                                                 const std::vector<int> &version,
                                                                 CheckFn &&check_fn) {
    std::stable_sort(mods.begin(), mods.end(),
                     [](const OutputModule &a, const OutputModule &b) { return a.weight > b.weight; });
    auto fits = [&](const OutputModule &m) {
        return !m.id.empty() && m.id != "dummy" &&
               (version.empty() || m.os_version.empty() || version_matches(version, m.os_version));
    };
    auto conflicts = [](const OutputModule &a, const OutputModule &b) {
        auto hits = [](const OutputModule &x, const OutputModule &y) {
            for (const auto &c : x.conflicts)
                if (c == y.id || (!y.group.empty() && c == y.group)) return true;
            return false;
        };
        return hits(a, b) || hits(b, a);
    };

    const OutputModule *video = nullptr;
    for (const auto &m : mods) {
        if (!m.video || !fits(m)) continue;
        if (check_fn(m.id, true)) {
            video = &m;
            break;
        }
    }
    if (!video) return {"", ""};

    if (video->audio && check_fn(video->id, false)) return {video->id, video->id};

    for (const auto &m : mods) {
        if (!m.audio || !fits(m) || &m == video || conflicts(m, *video)) continue;
        if (check_fn(m.id, false)) return {video->id, m.id};
    }
    return {video->id, ""};
}

inline bool is_ndl_module_name(const char *module_name) {
    return module_name != nullptr && std::strncmp(module_name, "ndl-", 4) == 0;
}

enum class VideoAreaBackend { None, Ndl, Lgnc };

inline VideoAreaBackend video_area_backend_for_module(const char *module_name) {
    if (is_ndl_module_name(module_name)) return VideoAreaBackend::Ndl;
    if (module_name != nullptr && std::strcmp(module_name, "lgnc") == 0) return VideoAreaBackend::Lgnc;
    return VideoAreaBackend::None;
}

}  // namespace xs::webos
