#include "companion_lan_addrs.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#if !defined(__EMSCRIPTEN__)
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/ioctl.h>
#endif

#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cstring>
#include <string_view>

namespace xs::companion {
namespace {

bool is_rfc1918_private(uint32_t host_ip) {
    const uint8_t a = static_cast<uint8_t>((host_ip >> 24) & 0xFFu);
    const uint8_t b = static_cast<uint8_t>((host_ip >> 16) & 0xFFu);
    if (a == 10u) return true;
    if (a == 172u && b >= 16u && b <= 31u) return true;
    if (a == 192u && b == 168u) return true;
    return false;
}

bool is_usable_lan_ipv4(uint32_t host_ip) {
    const uint8_t a = static_cast<uint8_t>((host_ip >> 24) & 0xFFu);
    const uint8_t b = static_cast<uint8_t>((host_ip >> 16) & 0xFFu);
    if (host_ip == 0u || host_ip == 0xFFFFFFFFu) return false;
    if (a == 0u || a == 127u) return false;                // unspecified / loopback
    if (a == 169u && b == 254u) return false;              // link-local
    if (a >= 224u) return false;                           // multicast / reserved
    return true;
}

bool is_virtual_iface_name(const char *name) {
    if (!name || !name[0]) return false;
    const std::string_view sv(name);
    return sv == "docker0" || sv.rfind("docker", 0) == 0 || sv.rfind("veth", 0) == 0 ||
           sv.rfind("virbr", 0) == 0 || sv.rfind("br-", 0) == 0 || sv.rfind("cni", 0) == 0 ||
           sv.rfind("podman", 0) == 0 || sv.rfind("tun", 0) == 0 || sv.rfind("tap", 0) == 0;
}

std::string ipv4_to_string(uint32_t net_ip) {
    in_addr addr{};
    addr.s_addr = net_ip;
    char buf[INET_ADDRSTRLEN] = {};
    if (!::inet_ntop(AF_INET, &addr, buf, sizeof(buf))) return {};
    return std::string(buf);
}

void push_unique_interface(std::vector<LanInterface> &out, LanInterface item) {
    for (const auto &existing : out) {
        if (existing.ipv4 == item.ipv4) return;
    }
    out.push_back(std::move(item));
}

#if !defined(__EMSCRIPTEN__)
void collect_from_ifaddrs_list(const struct ifaddrs *ifas, std::vector<LanInterface> &out) {
    for (const struct ifaddrs *ifa = ifas; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        const unsigned int flags = ifa->ifa_flags;
        if (!(flags & IFF_UP) || !(flags & IFF_RUNNING) || (flags & IFF_LOOPBACK)) continue;

        const auto *sin = reinterpret_cast<const sockaddr_in *>(ifa->ifa_addr);
        const uint32_t host_ip = ntohl(sin->sin_addr.s_addr);
        if (!is_usable_lan_ipv4(host_ip)) continue;

        uint32_t bcast_net = 0;
        if ((flags & IFF_BROADCAST) && ifa->ifa_broadaddr &&
            ifa->ifa_broadaddr->sa_family == AF_INET) {
            bcast_net =
                reinterpret_cast<const sockaddr_in *>(ifa->ifa_broadaddr)->sin_addr.s_addr;
        } else if (ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
            const uint32_t mask_net =
                reinterpret_cast<const sockaddr_in *>(ifa->ifa_netmask)->sin_addr.s_addr;
            if (mask_net != 0u && mask_net != 0xFFFFFFFFu) {
                bcast_net = (sin->sin_addr.s_addr & mask_net) | ~mask_net;
            }
        }

        LanInterface entry;
        entry.ipv4 = ipv4_to_string(sin->sin_addr.s_addr);
        if (bcast_net != 0u && bcast_net != 0xFFFFFFFFu) {
            entry.broadcast = ipv4_to_string(bcast_net);
        }
        entry.is_private = is_rfc1918_private(host_ip);
        entry.is_virtual = is_virtual_iface_name(ifa->ifa_name) || ((flags & IFF_POINTOPOINT) != 0);
        if (!entry.ipv4.empty()) push_unique_interface(out, std::move(entry));
    }
}
#endif

}  // namespace

std::optional<LanInterface> probe_default_route_ipv4() {
    // Non-blocking connected UDP probe to RFC 5737 TEST-NET-1 discard port sends zero packets.
    int sock_type = SOCK_DGRAM | SOCK_NONBLOCK;
#if !defined(__EMSCRIPTEN__) && defined(SOCK_CLOEXEC)
    sock_type |= SOCK_CLOEXEC;
#endif
    const int fd = ::socket(AF_INET, sock_type, IPPROTO_UDP);
    if (fd < 0) return std::nullopt;

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(9);
    if (::inet_pton(AF_INET, "192.0.2.1", &dst.sin_addr) != 1) {
        ::close(fd);
        return std::nullopt;
    }
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&dst), sizeof(dst)) != 0) {
        ::close(fd);
        return std::nullopt;
    }

    sockaddr_in local{};
    socklen_t local_len = sizeof(local);
    const int rc = ::getsockname(fd, reinterpret_cast<sockaddr *>(&local), &local_len);
    ::close(fd);
    if (rc != 0 || local.sin_family != AF_INET) return std::nullopt;

    const uint32_t host_ip = ntohl(local.sin_addr.s_addr);
    if (!is_usable_lan_ipv4(host_ip)) return std::nullopt;

    LanInterface entry;
    entry.ipv4 = ipv4_to_string(local.sin_addr.s_addr);
    entry.is_private = is_rfc1918_private(host_ip);
    if (entry.ipv4.empty()) return std::nullopt;
    return entry;
}

#if !defined(__EMSCRIPTEN__)
std::vector<LanInterface> enumerate_lan_ipv4_via_ioctl() {
    std::vector<LanInterface> out;
    int sock_type = SOCK_DGRAM | SOCK_NONBLOCK;
#ifdef SOCK_CLOEXEC
    sock_type |= SOCK_CLOEXEC;
#endif
    const int fd = ::socket(AF_INET, sock_type, 0);
    if (fd < 0) return out;

    std::vector<char> buf(64 * sizeof(struct ifreq), 0);
    struct ifconf ifc {};
    ifc.ifc_len = static_cast<int>(buf.size());
    ifc.ifc_buf = buf.data();
    if (::ioctl(fd, SIOCGIFCONF, &ifc) != 0 || ifc.ifc_len <= 0) {
        ::close(fd);
        return out;
    }

    const size_t total = std::min(buf.size(), static_cast<size_t>(ifc.ifc_len));
    size_t offset = 0;
    while (offset + sizeof(struct ifreq) <= total) {
        struct ifreq req {};
        std::memcpy(&req, buf.data() + offset, sizeof(req));
        offset += sizeof(struct ifreq);

        if (req.ifr_addr.sa_family != AF_INET) continue;
        const auto *sin = reinterpret_cast<const sockaddr_in *>(&req.ifr_addr);
        const uint32_t ip_net = sin->sin_addr.s_addr;
        const uint32_t host_ip = ntohl(ip_net);
        if (!is_usable_lan_ipv4(host_ip)) continue;

        struct ifreq flags_req {};
        std::memcpy(flags_req.ifr_name, req.ifr_name, IFNAMSIZ);
        if (::ioctl(fd, SIOCGIFFLAGS, &flags_req) != 0) continue;
        const unsigned int flags = static_cast<unsigned int>(flags_req.ifr_flags);
        if (!(flags & IFF_UP) || !(flags & IFF_RUNNING) || (flags & IFF_LOOPBACK)) continue;

        uint32_t bcast_net = 0;
        if (flags & IFF_BROADCAST) {
            struct ifreq bcast_req {};
            std::memcpy(bcast_req.ifr_name, req.ifr_name, IFNAMSIZ);
            if (::ioctl(fd, SIOCGIFBRDADDR, &bcast_req) == 0 &&
                bcast_req.ifr_broadaddr.sa_family == AF_INET) {
                bcast_net =
                    reinterpret_cast<const sockaddr_in *>(&bcast_req.ifr_broadaddr)->sin_addr.s_addr;
            }
        }
        if (bcast_net == 0u) {
            struct ifreq mask_req {};
            std::memcpy(mask_req.ifr_name, req.ifr_name, IFNAMSIZ);
            if (::ioctl(fd, SIOCGIFNETMASK, &mask_req) == 0 &&
                mask_req.ifr_netmask.sa_family == AF_INET) {
                const uint32_t mask_net =
                    reinterpret_cast<const sockaddr_in *>(&mask_req.ifr_netmask)->sin_addr.s_addr;
                if (mask_net != 0u && mask_net != 0xFFFFFFFFu) {
                    bcast_net = (ip_net & mask_net) | ~mask_net;
                }
            }
        }

        LanInterface entry;
        entry.ipv4 = ipv4_to_string(ip_net);
        if (bcast_net != 0u && bcast_net != 0xFFFFFFFFu) {
            entry.broadcast = ipv4_to_string(bcast_net);
        }
        entry.is_private = is_rfc1918_private(host_ip);
        entry.is_virtual = is_virtual_iface_name(req.ifr_name) || ((flags & IFF_POINTOPOINT) != 0);
        if (!entry.ipv4.empty()) push_unique_interface(out, std::move(entry));
    }

    ::close(fd);
    return out;
}
#endif

std::vector<LanInterface> enumerate_lan_ipv4_interfaces() {
    std::vector<LanInterface> out;
#if defined(__EMSCRIPTEN__)
    if (auto probed = probe_default_route_ipv4()) out.push_back(std::move(*probed));
    return out;
#elif defined(__ANDROID__)
    // Runtime lookup keeps Android minSdk 21-23 binaries loadable (getifaddrs arrived at API 24).
    using GetIfAddrsFn = int (*)(struct ifaddrs **);
    using FreeIfAddrsFn = void (*)(struct ifaddrs *);
    auto fn_getifaddrs = reinterpret_cast<GetIfAddrsFn>(::dlsym(RTLD_DEFAULT, "getifaddrs"));
    auto fn_freeifaddrs = reinterpret_cast<FreeIfAddrsFn>(::dlsym(RTLD_DEFAULT, "freeifaddrs"));
    if (fn_getifaddrs && fn_freeifaddrs) {
        struct ifaddrs *ifas = nullptr;
        if (fn_getifaddrs(&ifas) == 0 && ifas) {
            collect_from_ifaddrs_list(ifas, out);
            fn_freeifaddrs(ifas);
        }
    }
    if (out.empty()) out = enumerate_lan_ipv4_via_ioctl();
    if (out.empty()) {
        if (auto probed = probe_default_route_ipv4()) out.push_back(std::move(*probed));
    }
    return out;
#else
    struct ifaddrs *ifas = nullptr;
    if (::getifaddrs(&ifas) == 0 && ifas) {
        collect_from_ifaddrs_list(ifas, out);
        ::freeifaddrs(ifas);
    }
    if (out.empty()) out = enumerate_lan_ipv4_via_ioctl();
    if (out.empty()) {
        if (auto probed = probe_default_route_ipv4()) out.push_back(std::move(*probed));
    }
    return out;
#endif
}

std::string select_primary_lan_ipv4() {
    const auto ifaces = enumerate_lan_ipv4_interfaces();
    if (ifaces.empty()) return {};
    // Prefer physical RFC 1918 LAN interfaces over virtual bridges and non-private interfaces.
    for (const auto &iface : ifaces) {
        if (iface.is_private && !iface.is_virtual) return iface.ipv4;
    }
    for (const auto &iface : ifaces) {
        if (!iface.is_virtual) return iface.ipv4;
    }
    for (const auto &iface : ifaces) {
        if (iface.is_private) return iface.ipv4;
    }
    return ifaces.front().ipv4;
}

std::vector<std::string> discovery_broadcast_targets() {
    std::vector<std::string> targets;
    targets.push_back("255.255.255.255");
    for (const auto &iface : enumerate_lan_ipv4_interfaces()) {
        if (iface.broadcast.empty()) continue;
        if (std::find(targets.begin(), targets.end(), iface.broadcast) == targets.end()) {
            targets.push_back(iface.broadcast);
        }
    }
    return targets;
}

}  // namespace xs::companion
