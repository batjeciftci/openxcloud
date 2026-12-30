// Pure C++17 playtime and relative last-played formatters (no OS, SDL or clock headers).
#pragma once

#include <cstdint>
#include <limits>
#include <string>

namespace xs::application {

enum class RelativePlayedKind { None, JustNow, MinutesAgo, HoursAgo, DaysAgo, WeeksAgo };

struct RelativePlayed {
    RelativePlayedKind kind = RelativePlayedKind::None;
    int value = 0;
};

enum class RecencyBucket { None, Today, Yesterday, PastWeek, PastMonth, Older };

struct RemainingPlaytime {
    bool valid = false;
    bool less_than_minute = false;
    int hours = 0;
    int minutes = 0;
};

constexpr int64_t kSecondsPerMinute = 60;
constexpr int64_t kSecondsPerHour = 3600;
constexpr int64_t kSecondsPerDay = 86400;
constexpr int64_t kSecondsPerWeek = 7 * kSecondsPerDay;
constexpr int64_t kSecondsPerMonth = 30 * kSecondsPerDay;

inline int saturate_int(int64_t v) {
    if (v <= 0) return 0;
    const int64_t max_i = static_cast<int64_t>(std::numeric_limits<int>::max());
    return static_cast<int>(v > max_i ? max_i : v);
}

inline RelativePlayed format_relative_played(int64_t played_epoch, int64_t now_epoch) {
    if (played_epoch <= 0 || now_epoch <= 0 || played_epoch > now_epoch) return {};
    const int64_t diff = now_epoch - played_epoch;
    if (diff < kSecondsPerMinute) return {RelativePlayedKind::JustNow, 0};
    if (diff < kSecondsPerHour)
        return {RelativePlayedKind::MinutesAgo, saturate_int(diff / kSecondsPerMinute)};
    if (diff < kSecondsPerDay)
        return {RelativePlayedKind::HoursAgo, saturate_int(diff / kSecondsPerHour)};
    if (diff < kSecondsPerWeek)
        return {RelativePlayedKind::DaysAgo, saturate_int(diff / kSecondsPerDay)};
    return {RelativePlayedKind::WeeksAgo, saturate_int(diff / kSecondsPerWeek)};
}

inline RecencyBucket classify_recency_bucket(int64_t played_epoch, int64_t now_epoch) {
    if (played_epoch <= 0 || now_epoch <= 0 || played_epoch > now_epoch) return RecencyBucket::None;
    const int64_t diff = now_epoch - played_epoch;
    if (diff < kSecondsPerDay) return RecencyBucket::Today;
    if (diff < 2 * kSecondsPerDay) return RecencyBucket::Yesterday;
    if (diff < kSecondsPerWeek) return RecencyBucket::PastWeek;
    if (diff < kSecondsPerMonth) return RecencyBucket::PastMonth;
    return RecencyBucket::Older;
}

inline std::string format_playtime_minutes(int minutes) {
    if (minutes <= 0) return {};
    if (minutes < 60) return std::to_string(minutes) + "m";
    const int h = minutes / 60;
    const int m = minutes % 60;
    if (m == 0) return std::to_string(h) + "h";
    return std::to_string(h) + "h " + std::to_string(m) + "m";
}

inline RemainingPlaytime split_remaining_seconds(int seconds) {
    if (seconds <= 0) return {};
    if (seconds < 60) return {true, true, 0, 0};
    const int total_minutes = seconds / 60;
    return {true, false, total_minutes / 60, total_minutes % 60};
}

inline std::string format_remaining_seconds(int seconds) {
    const RemainingPlaytime r = split_remaining_seconds(seconds);
    if (!r.valid) return {};
    if (r.less_than_minute) return "< 1m left";
    if (r.hours <= 0) return std::to_string(r.minutes) + "m left";
    if (r.minutes == 0) return std::to_string(r.hours) + "h left";
    return std::to_string(r.hours) + "h " + std::to_string(r.minutes) + "m left";
}

}  // namespace xs::application
