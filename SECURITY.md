# Security policy

## Reporting

Do not report vulnerabilities in public issues, PRs or discussions. Use GitHub
**Security -> Report a vulnerability** on `github.com/batjeciftci/openxcloud`, or contact
[info@batuhanciftci.nl](mailto:info@batuhanciftci.nl) if advisories are unavailable.

Include affected version/commit, TV model and webOS version, the trust boundary crossed,
reproduction steps and redacted logs. Never include real tokens, valid device codes,
credentials, account data or another person's data. If a token may be exposed, sign out or
revoke it.

## Scope

In scope:

- Token or credential leakage from `conf/tokens.json`, logs, screenshots or sign-out.
- Auth/session flaws, including cross-account mixing or bypassing sign-in.
- Memory-safety issues reachable from untrusted JSON, SDP/ICE, data-channel messages, media
  payloads or downloaded images.
- Distribution integrity: tampered IPKs, hash/URL mismatch or workflow secret/token leaks.
- TV path/permission issues, including writes outside app directories or unnecessary root.
- Diagnostics bridge issues when explicitly enabled: network exposure, missing redaction,
  lease/rate-limit bypass or artifacts outside the app/local directory.

Out of scope: Microsoft/Xbox service or account issues, the private legacy Chromium
prototype, upstream third-party bugs without an OpenXCloud-specific impact, physical access
to an already-rooted TV, and the public OAuth client id (it is not a secret).

## Versions

Verify against the latest release, Preview build or `main`. Fixes ship in the next release.
There is no bug bounty. Credit is given in release notes on request.

## Disclosure

Non-critical issues may be fixed in a normal release without a separate advisory. For
critical issues, allow time for a fixed release before publishing details. GitHub Security
Advisories are reserved for critical vulnerabilities requiring user action.
