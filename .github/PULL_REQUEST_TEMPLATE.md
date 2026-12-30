## Summary

<!-- What changed, why, and linked issue. Keep it concise. -->

Fixes #

## Verification

- [ ] `make check` passed (boundaries + hygiene + C++ host tests + Python suites)
- [ ] `make test-san` passed (if touching concurrency, transport, or protocol code)
- [ ] Platform cross-build passed locally or in CI (webOS / Tizen / Android)
- [ ] Hardware tested (model + OS version) OR explicitly not hardware-tested:

## Visual proof

<!-- UI changes only: before/after screenshots with PII removed. Host fixture renders
(`make preview`) are smoke checks only. Otherwise write N/A. -->

N/A

## Risk

<!-- What can break, for whom, and how to roll back. -->

Low

## Checklist

- [ ] Targets `main`; focused on one topic
- [ ] Zero tokens, account data, private IPs, raw logs, or build outputs
- [ ] UI strings use `xs::i18n::tr(...)`; D-pad/remote/gamepad/touch parity checked
- [ ] `CHANGELOG.md` updated under `[Unreleased]` for user-visible changes
- [ ] `VERSION`, manifests, tags, and Homebrew assets unchanged
- [ ] Zero U+2014 em dashes; zero AI `Co-Authored-By` trailers; AI assistance disclosed
