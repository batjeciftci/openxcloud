// Internal shared helpers across the split Auth translation units.
#pragma once

#include <string>
#include <vector>

#include "auth.hpp"

namespace xs::auth_detail {

extern const char *const kScope;
extern const char *const kMsaToken;
extern const char *const kLptScope;
extern const char *const kOfferings[2];
extern const Headers kXblHeaders;
constexpr int kMaxTransientPollErrors = 5;

const char *client_id();
std::string normalize_region_bypass(const std::string &code);
const char *region_bypass_ip(const std::string &code);
double now_unix_seconds();
json jwt_claims(const std::string &jwt);
double jwt_expiry(const std::string &token);

[[noreturn]] void fail(const std::string &what, const Response &r);
bool is_transient_status(long status);
[[noreturn]] void throw_sign_in_transport_failure(const char *what, const Response &r);
[[noreturn]] void throw_xsts_failure(const char *what, const Response &r);

std::string trim_slash(std::string s);
std::string json_string(const json &j, const char *key);
bool json_bool(const json &j, const char *key, bool fallback = false);
double json_seconds(const json &j, const char *key, double fallback = 0);
int json_seconds_int(const json &j, const char *key, int fallback, int min_value, int max_value);

bool is_samsung_cse_base_uri(const std::string &base_uri);
bool parse_offering_login_response(const Response &h, const std::string &offering,
                                   const std::string &preferred_region, double now_ts,
                                   std::vector<std::string> &regions_out, CloudToken &out,
                                   std::string &err);
bool samsung_cse_probe_reachable(long status);

}  // namespace xs::auth_detail
