#include "companion_store.hpp"

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <limits>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "companion_crypto.hpp"
#include "application/companion_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs::companion {
namespace {

using nlohmann::json;

void cleanse_str(std::string &s) {
    if (!s.empty()) openssl_cleanse(&s[0], s.size());
    s.clear();
}

uint64_t read_u64_clamped(const json &j, const char *key, uint64_t fallback = 0) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return fallback;
    if (it->is_number_unsigned()) return it->get<uint64_t>();
    const int64_t v = it->get<int64_t>();
    return v < 0 ? fallback : static_cast<uint64_t>(v);
}

int64_t read_i64_clamped(const json &j, const char *key) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return 0;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        return v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                   ? std::numeric_limits<int64_t>::max()
                   : static_cast<int64_t>(v);
    }
    return std::max<int64_t>(0, it->get<int64_t>());
}

}  // namespace

void cleanse_store_data(CompanionStoreData &data) {
    for (auto &peer : data.peers) cleanse_str(peer.shared_secret_hex);
    for (auto &tv : data.tvs) cleanse_str(tv.shared_secret_hex);
    data.peers.clear();
    data.tvs.clear();
}

bool read_companion_file_bounded(const std::string &path, size_t max_bytes, std::string &out,
                                 bool *missing) {
    out.clear();
    if (missing) *missing = false;
    if (path.empty() || max_bytes == 0) return false;

    struct stat lst {};
    if (::lstat(path.c_str(), &lst) != 0) {
        if (missing && (errno == ENOENT || errno == ENOTDIR)) *missing = true;
        return false;
    }
    if (!S_ISREG(lst.st_mode) || lst.st_size < 0 ||
        static_cast<uint64_t>(lst.st_size) > static_cast<uint64_t>(max_bytes)) {
        return false;
    }

    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        if (missing && (errno == ENOENT || errno == ENOTDIR)) *missing = true;
        return false;
    }

    struct stat fst {};
    if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_size < 0 ||
        static_cast<uint64_t>(fst.st_size) > static_cast<uint64_t>(max_bytes)) {
        ::close(fd);
        return false;
    }

    std::string content;
    content.reserve(static_cast<size_t>(fst.st_size));
    char buf[4096];
    struct StackBufCleanser {
        char *ptr;
        size_t len;
        ~StackBufCleanser() { openssl_cleanse(ptr, len); }
    } buf_guard{buf, sizeof(buf)};
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            cleanse_str(content);
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        if (content.size() + static_cast<size_t>(n) > max_bytes) {
            cleanse_str(content);
            ::close(fd);
            return false;
        }
        content.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    out = std::move(content);
    return true;
}

CompanionStoreData parse_companion_store_text(const std::string &text, bool *valid) {
    if (valid) *valid = false;
    CompanionStoreData out;
    if (text.empty() || text.size() > kMaxStoreBytes) return out;
    if (text.find('\0') != std::string::npos) return out;

    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return out;

    auto ver = j.find("version");
    if (ver == j.end() || !ver->is_number_integer()) return out;
    const bool ver_ok = ver->is_number_unsigned()
                            ? (ver->get<uint64_t>() == static_cast<uint64_t>(kProtocolVersion))
                            : (ver->get<int64_t>() == static_cast<int64_t>(kProtocolVersion));
    if (!ver_ok) return out;

    auto lid = j.find("local_id");
    if (lid != j.end()) {
        if (!lid->is_string()) return out;
        std::string id = lid->get<std::string>();
        if (!id.empty() && !is_valid_id(id)) return out;
        out.local_id = std::move(id);
    }

    auto peers_it = j.find("peers");
    if (peers_it != j.end()) {
        if (!peers_it->is_array()) return out;
        std::unordered_set<std::string> seen;
        for (const auto &item : *peers_it) {
            if (out.peers.size() >= kMaxPairedDevices) break;
            if (!item.is_object()) continue;
            auto did = item.find("device_id");
            auto sec = item.find("shared_secret_hex");
            if (did == item.end() || !did->is_string() || sec == item.end() || !sec->is_string())
                continue;
            PairedPeer peer;
            peer.device_id = did->get<std::string>();
            peer.shared_secret_hex = sec->get<std::string>();
            if (!is_valid_id(peer.device_id) || !is_valid_key_hex(peer.shared_secret_hex)) {
                cleanse_str(peer.shared_secret_hex);
                continue;
            }
            if (!seen.insert(peer.device_id).second) {
                cleanse_str(peer.shared_secret_hex);
                continue;
            }
            auto lbl = item.find("label");
            peer.label = sanitize_label(
                (lbl != item.end() && lbl->is_string()) ? lbl->get<std::string>() : std::string(),
                "Companion");
            peer.last_seq = read_u64_clamped(item, "last_seq", 0);
            peer.paired_at_s = read_i64_clamped(item, "paired_at_s");
            out.peers.push_back(std::move(peer));
        }
    }

    auto tvs_it = j.find("tvs");
    if (tvs_it != j.end()) {
        if (!tvs_it->is_array()) {
            cleanse_store_data(out);
            return {};
        }
        std::unordered_set<std::string> seen;
        for (const auto &item : *tvs_it) {
            if (out.tvs.size() >= kMaxPairedDevices) break;
            if (!item.is_object()) continue;
            auto tid = item.find("tv_id");
            auto host = item.find("last_host");
            auto port = item.find("tcp_port");
            auto sec = item.find("shared_secret_hex");
            if (tid == item.end() || !tid->is_string() || host == item.end() || !host->is_string() ||
                port == item.end() || !port->is_number_integer() || sec == item.end() ||
                !sec->is_string()) {
                continue;
            }
            uint16_t parsed_port = 0;
            if (port->is_number_unsigned()) {
                const uint64_t pv = port->get<uint64_t>();
                if (pv == 0 || pv > 65535u) continue;
                parsed_port = static_cast<uint16_t>(pv);
            } else {
                const int64_t pv = port->get<int64_t>();
                if (pv <= 0 || pv > 65535) continue;
                parsed_port = static_cast<uint16_t>(pv);
            }

            PairedTv tv;
            tv.tv_id = tid->get<std::string>();
            tv.last_host = host->get<std::string>();
            tv.tcp_port = parsed_port;
            tv.shared_secret_hex = sec->get<std::string>();
            if (!is_valid_id(tv.tv_id) || !is_valid_ipv4(tv.last_host) ||
                !is_valid_key_hex(tv.shared_secret_hex)) {
                cleanse_str(tv.shared_secret_hex);
                continue;
            }
            if (!seen.insert(tv.tv_id).second) {
                cleanse_str(tv.shared_secret_hex);
                continue;
            }
            auto lbl = item.find("label");
            tv.label = sanitize_label(
                (lbl != item.end() && lbl->is_string()) ? lbl->get<std::string>() : std::string(),
                "OpenXCloud TV");
            tv.caps = static_cast<uint32_t>(
                std::min<uint64_t>(read_u64_clamped(item, "caps", caps::kController),
                                   std::numeric_limits<uint32_t>::max()));
            tv.next_seq = std::max<uint64_t>(1, read_u64_clamped(item, "next_seq", 1));
            tv.paired_at_s = read_i64_clamped(item, "paired_at_s");
            out.tvs.push_back(std::move(tv));
        }
    }

    if (valid) *valid = true;
    return out;
}

std::string serialize_companion_store_text(const CompanionStoreData &data) {
    json peers = json::array();
    std::unordered_set<std::string> seen_peers;
    for (const auto &peer : data.peers) {
        if (peers.size() >= kMaxPairedDevices) break;
        if (!is_valid_id(peer.device_id) || !is_valid_key_hex(peer.shared_secret_hex)) continue;
        if (!seen_peers.insert(peer.device_id).second) continue;
        peers.push_back(json{{"device_id", peer.device_id},
                             {"label", sanitize_label(peer.label, "Companion")},
                             {"shared_secret_hex", peer.shared_secret_hex},
                             {"last_seq", peer.last_seq},
                             {"paired_at_s", std::max<int64_t>(0, peer.paired_at_s)}});
    }

    json tvs = json::array();
    std::unordered_set<std::string> seen_tvs;
    for (const auto &tv : data.tvs) {
        if (tvs.size() >= kMaxPairedDevices) break;
        if (!is_valid_id(tv.tv_id) || !is_valid_ipv4(tv.last_host) || tv.tcp_port == 0 ||
            !is_valid_key_hex(tv.shared_secret_hex)) {
            continue;
        }
        if (!seen_tvs.insert(tv.tv_id).second) continue;
        tvs.push_back(json{{"tv_id", tv.tv_id},
                           {"label", sanitize_label(tv.label, "OpenXCloud TV")},
                           {"last_host", tv.last_host},
                           {"tcp_port", tv.tcp_port},
                           {"caps", tv.caps},
                           {"shared_secret_hex", tv.shared_secret_hex},
                           {"next_seq", std::max<uint64_t>(1, tv.next_seq)},
                           {"paired_at_s", std::max<int64_t>(0, tv.paired_at_s)}});
    }

    json root = {{"version", kProtocolVersion},
                 {"local_id", is_valid_id(data.local_id) ? data.local_id : std::string()},
                 {"peers", std::move(peers)},
                 {"tvs", std::move(tvs)}};
    return root.dump(2);
}

CompanionStoreData CompanionStore::load(bool *valid) {
    if (valid) *valid = false;
    auto loaded = storage_.load_bounded(kCompanionStoreKey, kMaxStoreBytes);
    if (!loaded) {
        LOGW("companion", "Companion store load failed: %s", loaded.error().message_key.c_str());
        return {};
    }
    if (!loaded->has_value() || (*loaded)->empty()) return {};
    std::string raw = std::move(**loaded);
    if (raw.size() > kMaxStoreBytes) {
        LOGW("companion", "Ignoring oversized %s (%zu bytes)", kCompanionStoreKey, raw.size());
        cleanse_str(raw);
        return {};
    }
    bool ok = false;
    CompanionStoreData data = parse_companion_store_text(raw, &ok);
    cleanse_str(raw);
    if (!ok) {
        LOGW("companion", "Ignoring malformed %s", kCompanionStoreKey);
        cleanse_store_data(data);
        return {};
    }
    if (valid) *valid = true;
    return data;
}

bool CompanionStore::save(const CompanionStoreData &data) {
    std::string text = serialize_companion_store_text(data);
    if (text.size() > kMaxStoreBytes) {
        LOGW("companion", "Companion store payload exceeds %zu bytes; not saved", kMaxStoreBytes);
        cleanse_str(text);
        return false;
    }
    auto saved = storage_.save(kCompanionStoreKey, text);
    cleanse_str(text);
    if (!saved) {
        LOGW("companion", "Companion store save failed: %s", saved.error().message_key.c_str());
        return false;
    }
    return true;
}

bool CompanionStore::wipe() {
    auto removed = storage_.remove(kCompanionStoreKey);
    if (!removed) {
        LOGW("companion", "Companion store wipe failed: %s", removed.error().message_key.c_str());
        return false;
    }
    return true;
}

CompanionStoreData CompanionStore::load_from_file(const std::string &path, bool *valid) {
    if (valid) *valid = false;
    std::string raw;
    bool missing = false;
    if (!read_companion_file_bounded(path, kMaxStoreBytes, raw, &missing)) {
        return {};
    }
    bool ok = false;
    CompanionStoreData data = parse_companion_store_text(raw, &ok);
    cleanse_str(raw);
    if (!ok) {
        cleanse_store_data(data);
        return {};
    }
    if (valid) *valid = true;
    return data;
}

}  // namespace xs::companion
