// Shared nlohmann::json field readers used by the split Xbox protocol translation units.
#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace xs::xbox_detail {

inline const nlohmann::json *child_object(const nlohmann::json &j, const char *key) {
    if (!j.is_object()) return nullptr;
    auto it = j.find(key);
    return it != j.end() && it->is_object() ? &*it : nullptr;
}

inline std::string string_field(const nlohmann::json &j, const char *key) {
    if (!j.is_object()) return "";
    auto it = j.find(key);
    if (it != j.end() && it->is_string()) return it->get<std::string>();
    return "";
}

}  // namespace xs::xbox_detail
