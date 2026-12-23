## Summary

<!-- What changed, why, and the linked issue. Keep it short. -->

Fixes #

## Testing

- [ ] Host tests: `cd native-app && ./tests/run-host-tests.sh`
- [ ] Cross-build tested locally or CI cross-build passed
- [ ] Device tested (TV model, webOS version) or not device-tested
- [ ] Logic tests added/updated where regression risk warrants it
- [ ] Verified on webOS 4.x and webOS 5+ where relevant

## Visual proof

<!-- UI changes only: before/after screenshots or video with PII removed. Host fixture
renders are smoke checks only. Otherwise write N/A and why. -->

N/A

## Risk

<!-- What can break, for whom, and how to roll back. -->

Low

## Checklist

- [ ] Targets `preview` branch; focused on one topic
- [ ] No tokens, account data, private IPs, raw logs or build outputs
- [ ] UI strings use `xs::i18n::tr(...)`; remote/controller navigation checked
- [ ] `CHANGELOG.md` updated under `[Unreleased]` for user-visible changes
- [ ] `VERSION`, `appinfo.json`, tags and Homebrew manifests unchanged
- [ ] Brand and independence rules respected
- [ ] AI assistance disclosed; only checks actually run are reported
