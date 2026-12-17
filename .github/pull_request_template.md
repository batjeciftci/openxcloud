## ELI5

<!-- Plain-language explanation of what changed, without jargon. -->

## What changed

<!-- User-visible before/after, the mechanism changed, and the files/surfaces affected. -->

## Why

<!-- The problem this solves and why this approach was chosen over alternatives. -->

## Linked issue

<!-- Outside contributors: open/link an issue for non-trivial changes. -->

Fixes #

## Visual proof

<!-- Required for UI or interaction changes: BEFORE/AFTER screenshots or video using real
TV catalog/library/console/game data with PII removed or masked (host fixture renders are
development smoke only, not final visual proof). Never include real account names, tokens,
emails, private IPs or personal avatar photos; see docs/DIAGNOSTICS.md.
If there is no visual change, write exactly: N/A — <reason>. -->

N/A — 

## Testing

<!-- Commands actually run and real-hardware results. State TV model + webOS version or
explicitly write "not device-tested". -->

- [ ] Host tests pass: `cd native-app && ./tests/run-host-tests.sh`
- [ ] Cross-build succeeds (`tools/build-webos.sh`), or CI cross-build verified
- [ ] Tested on device: <!-- model + webOS version, or N/A -->
- [ ] Pure-logic tests added/updated, or explained why not
- [ ] Verified on webOS 4.x and webOS 5+ where relevant (NDL/evdev/cloudgame_active)

## Performance

<!-- Required. Does this affect 60 Hz input, video/audio decode or feed, catalog/artwork
loading, memory, startup or network requests? Say how you measured or reasoned about it,
or finish: "None, because ..." -->

None, because 

## Risk and rollback

<!-- What can break and for whom? Call out settings/token compatibility, app id, webOS 4
vs 5+, controller/remote input, i18n layout, Homebrew manifest/assets. Say how to revert
and what a revert would not undo. -->

**Level:** Low / Medium / High

## AI disclosure

<!-- Optional: which AI tool/model assisted, if any. Never paste secrets or private data. -->

N/A

## Review notes

- [ ] Independence/brand check: no Xbox/Microsoft/LG/Samsung branding or implied
      affiliation; platform-neutral copy unless the platform tree requires it
- [ ] Security/privacy: no tokens, account data, private IPs, logs or build outputs
- [ ] Cross-platform impact considered (webOS 4/5+, planned Tizen/Android shared code)
- [ ] Public API/behavior changes documented in `native-app/README.md` / `CHANGELOG.md`

## Checklist

- [ ] Change is small and focused on one topic
- [ ] All visible UI strings use `xs::i18n::tr(...)` with translations or explicit fallback
- [ ] UI uses theme tokens and remains navigable with TV remote + controller D-pad/A/B
- [ ] `CHANGELOG.md` updated under `[Unreleased]` for user-visible changes
- [ ] Version numbers, tags and Homebrew manifests not changed (maintainer-managed)
- [ ] Self-reviewed for correctness, security and performance
