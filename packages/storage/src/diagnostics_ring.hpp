// Bounded, sanitized in-memory log ring for the local diagnostics adapter.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xs::diagnostics {

struct DiagnosticLogRecord {
    uint64_t seq = 0;
    std::string time;
    std::string level;  // debug | info | warn | error
    std::string tag;
    std::string message;
};

struct LogQuery {
    uint64_t since = 0;      // return records with seq > since
    size_t limit = 100;      // clamped to [1, kMaxQueryLimit]
    std::string level;       // empty = any
    std::string tag;         // empty = any
    std::string contains;    // empty = any
};

class DiagnosticLogRing {
public:
    static constexpr size_t kDefaultCapacity = 512;
    static constexpr size_t kDefaultMaxMessageBytes = 2048;
    static constexpr size_t kMaxQueryLimit = 200;

    DiagnosticLogRing(size_t capacity = kDefaultCapacity, size_t max_message_bytes = kDefaultMaxMessageBytes);

    // Redacts secrets, truncates to the message bound and appends; returns the new sequence number.
    uint64_t add(const std::string &time, const std::string &level, const std::string &tag,
                 const std::string &message, const std::vector<std::string> &private_terms = {});
    std::vector<DiagnosticLogRecord> query(const LogQuery &q) const;

    size_t size() const { return records_.size(); }
    size_t capacity() const { return capacity_; }
    uint64_t next_seq() const { return next_seq_; }
    uint64_t latest_seq() const { return next_seq_ > 0 ? next_seq_ - 1 : 0; }

private:
    size_t capacity_;
    size_t max_message_bytes_;
    std::vector<DiagnosticLogRecord> records_;  // ring kept in chronological order
    size_t head_ = 0;
    uint64_t next_seq_ = 1;
};

}  // namespace xs::diagnostics
