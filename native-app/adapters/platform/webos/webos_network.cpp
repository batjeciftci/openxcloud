#include "adapters/platform/webos/webos_network.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <string>

#include <nlohmann/json.hpp>

#include "adapters/platform/webos/webos_luna.hpp"
#include "core/ports/log_port.hpp"

namespace xs::webos {

using nlohmann::json;

ReceiveBufferProbe probe_receive_buffer() {
    static ReceiveBufferProbe cached = [] {
        ReceiveBufferProbe out;
        const int want = 1024 * 1024;
        out.requested_bytes = want;
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            LOGW("net", "UDP receive buffer probe: socket() failed");
            return out;
        }
        int rc = setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &want, sizeof want);
        int effective = 0;
        socklen_t len = sizeof effective;
        if (getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &effective, &len) == 0) {
            out.ok = rc == 0;
            out.effective_bytes = effective;
            out.effective_kib = effective / 1024;
        }
        close(fd);
        LOGI("net", "UDP receive buffer probe: requested %d KiB, effective %d KiB (raw getsockopt %d bytes)",
             want / 1024, out.effective_kib, out.effective_bytes);
        return out;
    }();
    return cached;
}

int receive_buffer_kib() { return probe_receive_buffer().effective_kib; }

LinkHint parse_connection_manager_link(const std::string &raw) {
    size_t a = raw.find('{'), b = raw.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return LinkHint::Unknown;
    json j = json::parse(raw.substr(a, b - a + 1), nullptr, false);
    if (!j.is_object()) return LinkHint::Unknown;
    auto connected = [&](const char *key) {
        if (!j.contains(key) || !j[key].is_object()) return false;
        const auto &o = j[key];
        if (o.contains("state") && o["state"].is_string() && o["state"] == "connected") return true;
        if (o.contains("isConnected") && o["isConnected"].is_boolean() && o["isConnected"].get<bool>()) return true;
        if (o.contains("connected") && o["connected"].is_boolean() && o["connected"].get<bool>()) return true;
        return false;
    };
    if (connected("wired")) return LinkHint::Ethernet;
    if (connected("wifi")) return LinkHint::Wifi;
    if (j.contains("networkType") && j["networkType"].is_string()) {
        const std::string t = j["networkType"].get<std::string>();
        if (t == "wired" || t == "ethernet") return LinkHint::Ethernet;
        if (t == "wifi" || t == "wireless") return LinkHint::Wifi;
    }
    return LinkHint::Unknown;
}

LinkHint detect_link_hint() {
    static LinkHint cached = [] {
        const std::string raw = luna_send("luna://com.webos.service.connectionmanager/getStatus", "{}", 1500);
        LinkHint hint = parse_connection_manager_link(raw);
        const char *name = hint == LinkHint::Ethernet ? "Ethernet"
                           : hint == LinkHint::Wifi   ? "Wi-Fi"
                                                      : "unknown (Ethernet/unknown Auto ceiling)";
        LOGI("net", "Link hint: %s", name);
        return hint;
    }();
    return cached;
}

}  // namespace xs::webos
