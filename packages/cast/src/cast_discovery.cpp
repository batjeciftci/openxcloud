// mDNS Google Cast receiver discovery for GoogleCastService.
#include "google_cast_service.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cast_service_internal.hpp"
#include "companion_lan_addrs.hpp"
#include "mdns_parser.hpp"
#include "ports/log_port.hpp"

namespace xs::cast {
namespace {

struct MulticastLockGuard {
    std::function<void(bool)> fn;
    bool held = false;
    explicit MulticastLockGuard(std::function<void(bool)> lock_fn) : fn(std::move(lock_fn)) {
        if (fn) {
            fn(true);
            held = true;
        }
    }
    ~MulticastLockGuard() {
        if (held && fn) {
            fn(false);
            held = false;
        }
    }
};

void send_mdns_query_to_interfaces(int sock_fd, const std::vector<uint8_t> &packet,
                                   const std::vector<std::string> &iface_ips) {
    if (sock_fd < 0 || packet.empty()) return;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(kMdnsPort);
    if (::inet_pton(AF_INET, kMdnsMulticastIpv4, &dst.sin_addr) != 1) return;

    if (iface_ips.empty()) {
        (void)::sendto(sock_fd, packet.data(), packet.size(), 0,
                       reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        return;
    }
    for (const std::string &ip : iface_ips) {
        in_addr if_addr{};
        if (::inet_pton(AF_INET, ip.c_str(), &if_addr) != 1) continue;
        (void)::setsockopt(sock_fd, IPPROTO_IP, IP_MULTICAST_IF, &if_addr, sizeof(if_addr));
        (void)::sendto(sock_fd, packet.data(), packet.size(), 0,
                       reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
    }
}

}  // namespace

std::vector<CastDevice> GoogleCastService::discover_devices(int timeout_ms, CancelCheck cancelled) {
    const int scan_ms = std::clamp(timeout_ms, 200, 10000);
    MulticastLockGuard multicast_guard(options_.set_multicast_lock);

    std::vector<std::string> iface_ips;
    for (const auto &iface : companion::enumerate_lan_ipv4_interfaces()) {
        if (!iface.is_private || iface.is_virtual || iface.ipv4.empty()) continue;
        if (std::find(iface_ips.begin(), iface_ips.end(), iface.ipv4) == iface_ips.end()) {
            iface_ips.push_back(iface.ipv4);
        }
    }

    int unicast_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (unicast_fd >= 0) {
        (void)detail::set_nonblocking_cloexec(unicast_fd);
        const unsigned char ttl = 255;
        (void)::setsockopt(unicast_fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind_addr.sin_port = 0;
        (void)::bind(unicast_fd, reinterpret_cast<const sockaddr *>(&bind_addr), sizeof(bind_addr));
    }

    int mcast_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (mcast_fd >= 0) {
        (void)detail::set_nonblocking_cloexec(mcast_fd);
        int one = 1;
        (void)::setsockopt(mcast_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
        (void)::setsockopt(mcast_fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
        sockaddr_in maddr{};
        maddr.sin_family = AF_INET;
        maddr.sin_addr.s_addr = htonl(INADDR_ANY);
        maddr.sin_port = htons(kMdnsPort);
        if (::bind(mcast_fd, reinterpret_cast<const sockaddr *>(&maddr), sizeof(maddr)) != 0) {
            ::close(mcast_fd);
            mcast_fd = -1;
        } else {
            ip_mreq mreq{};
            if (::inet_pton(AF_INET, kMdnsMulticastIpv4, &mreq.imr_multiaddr) == 1) {
                if (iface_ips.empty()) {
                    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
                    (void)::setsockopt(mcast_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
                } else {
                    for (const std::string &ip : iface_ips) {
                        if (::inet_pton(AF_INET, ip.c_str(), &mreq.imr_interface) == 1) {
                            (void)::setsockopt(mcast_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq,
                                               sizeof(mreq));
                        }
                    }
                }
            }
        }
    }

    if (unicast_fd < 0 && mcast_fd < 0) {
        LOGW("cast", "mDNS discovery unavailable: failed to open UDP sockets");
        return {};
    }

    const std::vector<uint8_t> qu_query = build_mdns_googlecast_query(true);
    const std::vector<uint8_t> qm_query = build_mdns_googlecast_query(false);
    const int tx_fd = unicast_fd >= 0 ? unicast_fd : mcast_fd;
    send_mdns_query_to_interfaces(tx_fd, qu_query, iface_ips);

    MdnsCastAccumulator acc(false);
    const int64_t start_ms = detail::steady_now_ms();
    const int64_t deadline_ms = start_ms + scan_ms;
    bool sent_qm_burst = false;
    std::set<std::string> queried_instances;
    std::set<std::string> queried_targets;

    uint8_t rx_buf[4096];
    while (detail::steady_now_ms() < deadline_ms) {
        if (cancelled && cancelled()) break;
        const int64_t now = detail::steady_now_ms();
        if (!sent_qm_burst && now - start_ms >= 350) {
            sent_qm_burst = true;
            send_mdns_query_to_interfaces(tx_fd, qm_query, iface_ips);
        }

        pollfd pfds[2]{};
        nfds_t nfds = 0;
        if (unicast_fd >= 0) {
            pfds[nfds].fd = unicast_fd;
            pfds[nfds].events = POLLIN;
            ++nfds;
        }
        if (mcast_fd >= 0) {
            pfds[nfds].fd = mcast_fd;
            pfds[nfds].events = POLLIN;
            ++nfds;
        }
        const int wait_ms =
            static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, deadline_ms - now)));
        const int rc = ::poll(pfds, nfds, wait_ms);
        if (rc > 0) {
            for (nfds_t i = 0; i < nfds; ++i) {
                if ((pfds[i].revents & POLLIN) == 0) continue;
                for (int burst = 0; burst < 32; ++burst) {
                    const ssize_t n = ::recvfrom(pfds[i].fd, rx_buf, sizeof(rx_buf), 0, nullptr, nullptr);
                    if (n <= 0) break;
                    (void)acc.ingest_packet(rx_buf, static_cast<size_t>(n));
                }
            }
            for (const std::string &inst : acc.unresolved_instances()) {
                if (queried_instances.insert(inst).second) {
                    send_mdns_query_to_interfaces(tx_fd, build_mdns_query(inst, kDnsTypeSrv, true),
                                                  iface_ips);
                    send_mdns_query_to_interfaces(tx_fd, build_mdns_query(inst, kDnsTypeTxt, true),
                                                  iface_ips);
                }
            }
            for (const std::string &target : acc.unresolved_targets()) {
                if (queried_targets.insert(target).second) {
                    send_mdns_query_to_interfaces(tx_fd, build_mdns_query(target, kDnsTypeA, true),
                                                  iface_ips);
                }
            }
        }
    }

    if (unicast_fd >= 0) ::close(unicast_fd);
    if (mcast_fd >= 0) ::close(mcast_fd);

    std::vector<CastDevice> devices = acc.video_devices();
    LOGI("cast", "mDNS scan found %zu video-capable Google Cast receiver(s)", devices.size());
    return devices;
}

}  // namespace xs::cast
