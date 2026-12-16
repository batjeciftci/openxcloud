// Pure redaction for diagnostics logs, markers and state snapshots.
// Removes credentials, auth/device codes, emails, account identifiers, IPs, MAC/serial-like
// identifiers, URL query strings and long opaque tokens before anything leaves the app.
#pragma once

#include <string>
#include <vector>

#include "ports/diagnostics_port.hpp"

namespace xs::application {

// Redacts pattern-defined secrets from one free-form string (log line, marker, label).
std::string redact_secrets(const std::string &text);

// Also redacts known private literals (current profile names, device code) case-insensitively.
std::string redact_secrets(const std::string &text, const std::vector<std::string> &private_terms);

// Applies redaction to every free-form string in a diagnostics snapshot.
ports::DiagnosticState sanitize_diagnostic_state(ports::DiagnosticState state,
                                                 const std::vector<std::string> &private_terms = {});

}  // namespace xs::application
