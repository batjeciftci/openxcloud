# Security policy

## Reporting a vulnerability

**Do not report exploitable vulnerabilities in public GitHub issues, pull requests, or
discussions.** Report them privately through GitHub's
**Security → Report a vulnerability** (Security Advisories) on the repository
`https://github.com/batjeciftci/openxcloud/security/advisories/new` (replace the owner/repo
with the final published location if the project name changes; see `PROJECT_NAME.md`).
If GitHub advisories are unavailable, contact the maintainers privately through the
contact listed on the repository profile/GitHub organization.

Please include:

- affected component/version (IPK version, TV model, webOS version; commit hash if built
  from `main`);
- a concise description of the trust boundary crossed (attacker starting access and gained
  capability);
- reproduction steps or a proof of concept verified against the latest release or `main`;
- any relevant logs with tokens, gamertags, emails, and private IPs redacted.

Do not include real access/refresh tokens, device codes still valid, account credentials,
or another person's data in the report. If a token may be exposed, revoke the session /
sign out on the device.

## Scope

In scope (examples):

- Credential/token leakage: `conf/tokens.json` (0600) or tokens in logs, crash output, or
  screenshots produced by the app; sign-out failing to delete tokens.
- Authentication/session flaws: bypassing sign-in, mixing sessions between accounts, or
  accepting unauthenticated/forged session/stream data in ways that affect the user's
  account or device.
- Memory-safety issues reachable from untrusted input: catalog/session JSON, SDP/ICE
  strings, WebRTC data-channel messages, media payloads (H.264/Opus), image/artwork files
  downloaded from remote servers.
- Update/distribution integrity: anything that lets a tampered IPK or `ipkUrl`/hash
  mismatch install silently, or a workflow that leaks repository secrets/write tokens.
- Path/permission issues on the TV: writing outside the app's `conf/`/cache dirs, opening
  devices with excessive permissions, or requiring root when the manifest claims
  `rootRequired: false`.
- Dev diagnostics bridge issues when explicitly enabled with `conf/debug` or `XS_DEBUG=1`:
  listening beyond the app-private Unix socket, failing to redact tokens/codes/account data,
  exposing raw input/shell commands, bypassing the exclusive lease/rate limit or panic/resume
  isolation, or writing captures outside the local git-ignored dir.

Out of scope:

- Vulnerabilities in Microsoft's Xbox/xCloud services, the user's account, console, or
  network; report those to Microsoft.
- The legacy Chromium-kiosk prototype path (not shipped in this repository): those
  instructions intentionally root/modify the TV and use third-party Chromium; issues in
  Chromium should be reported upstream.
- Third-party libraries unless OpenXCloud's use makes the issue worse; report upstream and
  open a normal issue so we can bump the dependency.
- Physical access / already-rooted TV attacks, same-user local access, the public OAuth
  client ID (it is a public client by design; no secret is embedded), and missing
  hardening suggestions without a demonstrated issue.

## Supported versions

| Version | Supported |
|---|---|
| Latest 1.x release | Yes: fixes ship in the next release |
| 1.x older releases | Best effort; upgrade to latest |
| 0.x pre-releases / prototype builds (`com.xboxcloud.native`) | No |

Verify against the latest release or `main` before reporting. There is no bug bounty
program. Fixes are credited in release notes when requested.

## Disclosure

We prefer fast fixes over long embargoes. For non-critical issues we may publish a normal
fix release without a separate advisory. For critical issues, allow a reasonable window
for a release containing the fix before publishing exploit details. Published GitHub
Security Advisories are reserved for critical vulnerabilities that require urgent user
action (e.g. rotating tokens or updating immediately).
