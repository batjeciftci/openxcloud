## Release `vX.Y.Z`

- [ ] `native-app/tools/prepare-release.sh X.Y.Z` run; `VERSION`, `appinfo.json` and `CHANGELOG.md` updated
- [ ] Host tests and cross-build pass; exit criteria in `docs/SEMVER.md` met
- [ ] Device verification recorded (TV model, webOS version) or not device-tested
- [ ] Release prep commit pushed to `main`; tag `vX.Y.Z` pushed
- [ ] Draft GitHub release checked (extracted notes, IPK, `apps.json`, single manifest, description) and published
- [ ] `homebrew/apps.json` regenerated from the published IPK with matching URL, SHA-256, sizes and description URL
- [ ] Upgrade/install note included for app id, settings or token changes

## Risk

Low. <!-- What can regress, and how to roll forward or revert. -->
