## Release `vX.Y.Z`

- [ ] Promotion from `preview` tested and merged to `main`
- [ ] `VERSION` and `native-app/webos/app/appinfo.json` match the tag without `v`
- [ ] `CHANGELOG.md` `[Unreleased]` moved under `[X.Y.Z] - YYYY-MM-DD`
- [ ] Host tests and cross-build pass; exit criteria in `docs/SEMVER.md` met
- [ ] Device verification recorded (TV model, webOS version) or not device-tested
- [ ] Tag pushed; draft GitHub release checked and published
- [ ] `homebrew/apps.json` regenerated from the published IPK with matching URL, SHA-256, sizes and description URL
- [ ] Upgrade/install note included for app id, settings or token changes
- [ ] `main` merged back into `preview`

## Risk

Low. <!-- What can regress, and how to roll forward or revert. -->
