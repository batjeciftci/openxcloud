// Opt-in BYO Samsung TV TLS 1.2 client certificate lookup (conf/samsung_mtls.*).
#pragma once

#include <cstddef>
#include <string>

namespace xs {

struct ClientCertConfig {
    std::string cert_path;
    std::string key_path;
};

namespace http {

inline constexpr size_t kMaxClientCertFileBytes = 256u * 1024u;

enum class ClientCertStatus {
    Absent,
    Incomplete,
    Invalid,
    Valid,
};

struct ClientCertLookup {
    ClientCertStatus status = ClientCertStatus::Absent;
    ClientCertConfig config;
};

// Checks only <conf_dir>/samsung_mtls.pem and <conf_dir>/samsung_mtls.key: regular non-empty
// files within kMaxClientCertFileBytes carrying PEM markers. Never logs file content.
ClientCertLookup load_client_cert_from_dir(const std::string &conf_dir);

}  // namespace http
}  // namespace xs
