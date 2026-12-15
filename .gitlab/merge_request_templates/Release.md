## Release

Version: `vX.Y.Z`

- [ ] `VERSION` and `native-app/webos/app/appinfo.json` agree with the tag (no `v` prefix in files)
- [ ] `CHANGELOG.md`: `[Unreleased]` moved to `[X.Y.Z] - YYYY-MM-DD`
- [ ] Host tests pass (`cd native-app && ./tests/run-host-tests.sh`)
- [ ] Cross-build succeeds and release exit criteria in `docs/SEMVER.md` are met
- [ ] Device verification recorded: <!-- TV model + webOS version(s) / not device-tested -->
- [ ] GitHub Release `vX.Y.Z` published (not draft) with the exact IPK filename
- [ ] `homebrew/apps.json` regenerated from the published IPK; `version`, `ipkUrl`,
      `ipkHash.sha256`, `ipkSize`, `installedSize` match the downloaded asset
- [ ] All copies of `apps.json` and the Homebrew `iconUri`/`sourceUrl` URLs resolve after push
- [ ] Upgrade/install note included (app id changes, settings/tokens migration, prototype uninstall)

## Risk

**Level:** Low / Medium / High

<!-- What could regress for users, and how to roll forward/revert if the release is bad. -->
