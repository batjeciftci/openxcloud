## Summary

<!-- Plain-language explanation of what changed and the user-visible before/after. -->

## Why

<!-- The problem this solves and why this approach was chosen over alternatives. -->

## Linked issue

Fixes #

## Testing

<!-- Commands run (e.g. native-app/tests/run-host-tests.sh) and what was tested on real hardware (TV model, webOS version) or state "not device-tested". -->

- [ ] Host tests pass (`native-app/tests/run-host-tests.sh`)
- [ ] Cross-build succeeds (or CI cross-build verified)
- [ ] Tested on device: <!-- TV model + webOS version, or N/A -->
- [ ] Tests added/updated for pure logic changes, or explained why not

## Visual proof

<!-- Required for UI changes: before/after screenshots using seeded/test data only. Never include real account data, tokens, or IPs. Write "N/A — <reason>" if no visual change. -->

## Risk / rollback

<!-- What could break (settings/token compatibility, webOS 4 vs 5+, controller/remote navigation, i18n layout) and how a revert behaves. -->

**Risk level:** <!-- Low / Medium / High -->

## Checklist

- [ ] Change is small and focused on one topic
- [ ] No tokens, account identifiers, private IPs, build outputs, or captured streams committed
- [ ] All visible UI strings wrapped in `xs::i18n::tr(...)` with translations/fallback updated
- [ ] UI changes use theme tokens (contrast, focus ring, rounded cards) and remain navigable with TV remote D-pad + controller D-pad/A/B
- [ ] `CHANGELOG.md` updated under `[Unreleased]` for user-visible changes
- [ ] Version numbers/tags/Homebrew manifest not changed (maintainer-managed)
- [ ] Self-reviewed for correctness, security, and performance
