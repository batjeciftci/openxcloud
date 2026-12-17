## ELI5

<!-- Plain-language explanation of what changed, without jargon. -->

## What changed

<!-- User-visible before/after, the mechanism changed, and affected files/surfaces. -->

## Why

<!-- The problem this solves and why this approach was chosen over alternatives. -->

## Linked issue

Fixes #

## Visual proof

<!-- Required for UI/interaction changes: BEFORE/AFTER screenshots or video with real TV
catalog/library/console/game data and PII removed or masked (host fixture renders are
development smoke only, not final visual proof). Never include real account data, tokens,
emails, private IPs or personal avatar photos; see docs/DIAGNOSTICS.md. If none, write
N/A followed by the reason. -->

N/A — 

## Testing

- [ ] Host tests pass: `cd native-app && ./tests/run-host-tests.sh`
- [ ] Cross-build succeeds (`tools/build-webos.sh`), or CI cross-build verified
- [ ] Tested on device: <!-- TV model + webOS version, or N/A -->
- [ ] Pure-logic tests added/updated, or explained why not
- [ ] Verified on webOS 4.x and webOS 5+ where relevant

## Performance

<!-- Effect on 60 Hz input, decode/feed path, catalog/artwork, memory, startup or network.
Finish: "None, because ..." or explain measurement/reasoning. -->

None, because 

## Risk and rollback

**Level:** Low / Medium / High

<!-- What can break, for whom, and how to revert. Note settings/token compatibility,
app id, webOS 4 vs 5+, input, i18n and Homebrew manifest/assets. -->

## AI disclosure

<!-- Optional: AI tool/model used. Never paste secrets or private data. -->

N/A

## Checklist

- [ ] Focused change; independence/brand rules respected (no implied Xbox/Microsoft/LG/Samsung affiliation)
- [ ] No tokens, account data, private IPs, build outputs or `.local/` content committed
- [ ] UI strings use `xs::i18n::tr(...)`; theme tokens + remote/controller navigation checked
- [ ] `CHANGELOG.md` updated under `[Unreleased]` for user-visible changes
- [ ] Version numbers, tags and Homebrew manifests not changed (maintainer-managed)
- [ ] Self-reviewed for correctness, security and performance
