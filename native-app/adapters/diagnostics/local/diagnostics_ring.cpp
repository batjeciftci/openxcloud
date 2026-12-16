#include "adapters/diagnostics/local/diagnostics_ring.hpp"

#include <algorithm>

#include "core/application/diagnostics_redaction.hpp"

namespace xs::diagnostics {
namespace {

std::string truncate_bytes(const std::string &s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    if (max_bytes <= 3) return s.substr(0, max_bytes);
    return s.substr(0, max_bytes - 3) + "...";
}

}  // namespace

DiagnosticLogRing::DiagnosticLogRing(size_t capacity, size_t max_message_bytes)
    : capacity_(std::max<size_t>(1, capacity)),
      max_message_bytes_(std::max<size_t>(64, max_message_bytes)) {}

uint64_t DiagnosticLogRing::add(const std::string &time, const std::string &level, const std::string &tag,
                                const std::string &message, const std::vector<std::string> &private_terms) {
    DiagnosticLogRecord rec;
    rec.seq = next_seq_++;
    rec.time = truncate_bytes(application::redact_secrets(time), 64);
    rec.level = truncate_bytes(application::redact_secrets(level), 16);
    rec.tag = truncate_bytes(application::redact_secrets(tag), 64);
    rec.message = truncate_bytes(application::redact_secrets(message, private_terms), max_message_bytes_);
    if (records_.size() < capacity_) {
        records_.push_back(std::move(rec));
    } else {
        records_[head_] = std::move(rec);
        head_ = (head_ + 1) % capacity_;
    }
    return next_seq_ - 1;
}

std::vector<DiagnosticLogRecord> DiagnosticLogRing::query(const LogQuery &q) const {
    std::vector<DiagnosticLogRecord> out;
    size_t limit = std::clamp<size_t>(q.limit, 1, kMaxQueryLimit);
    size_t n = records_.size();
    for (size_t i = 0; i < n; i++) {
        const DiagnosticLogRecord &rec = records_[(head_ + i) % n];
        if (rec.seq <= q.since) continue;
        if (!q.level.empty() && rec.level != q.level) continue;
        if (!q.tag.empty() && rec.tag != q.tag) continue;
        if (!q.contains.empty() && rec.message.find(q.contains) == std::string::npos &&
            rec.tag.find(q.contains) == std::string::npos)
            continue;
        out.push_back(rec);
        if (out.size() >= limit) break;
    }
    return out;
}

}  // namespace xs::diagnostics
