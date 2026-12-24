# Versioning and release policy

OpenXCloud follows [Semantic Versioning 2.0.0](https://semver.org/) from the first public
release. The version lives in [`../VERSION`](../VERSION) (currently `0.4.1`). `1.0.0` is the
first stable release.

## Version line

- Public releases use `0.y.z` until `1.0.0`.
- `1.0.0` requires:
  1. Legacy webOS 4 hardware verified end to end: install, authentication, catalog, cloud and
     Remote Play streams, remote and controller input, settings persistence.
  2. Modern webOS re-verified with a release build for install, catalog, streaming,
     controllers and updates.
  3. Host tests and CI green.
  4. Published Homebrew manifest with real URLs and matching IPK hash/size.
  5. No open P0/P1 bugs; changelog, translations and docs complete.
- Pre-1.0 releases may change internal storage or settings formats with a changelog note.

## SemVer rules

| Bump | When |
|---|---|
| MAJOR (`X.0.0`) | Incompatible user-visible or storage-format change |
| MINOR (`x.Y.0`) | New user-facing capability, language, platform or setting |
| PATCH (`x.y.Z`) | Bug fix, translation, asset, dependency or fallback fix |

- Prerelease tags are `X.Y.Z-rc.N`; do not publish them to the release Homebrew manifest
  unless explicitly marked as a prerelease channel.
- Build metadata is not used in `VERSION` or tags.
- Maintainers bump versions at release time; feature and fix PRs do not change `VERSION` or
  `appinfo.json`.
- `VERSION`, app tag `vX.Y.Z`, `native-app/webos/app/appinfo.json`, IPK filename and Homebrew
  manifest version must agree.

## Branch model: Git Flow-lite

- `preview`: integration and tester branch. Feature/fix PRs target `preview`. Pushing to
  `preview` runs CI and publishes the rolling Preview channel.
- `main`: stable branch. Promote tested `preview` changes through a PR (`preview` -> `main`,
  regular merge). Merges to `main` run CI only; they do not publish Preview or release.
- Release: update `VERSION`, `appinfo.json` and `CHANGELOG.md` on `main`, tag `vX.Y.Z`, and
  publish the draft GitHub release. Only `v*` tags trigger the release workflow.
- After release-prep or hotfix commits on `main`, merge `main` back into `preview` to keep
  the branches in sync.
- `pull_request` builds run CI only. Preview publishing is restricted to `preview` branch
  pushes and manual dispatch run on the `preview` branch.

## Release process

1. Promote accepted `preview` changes to `main`.
2. Move `[Unreleased]` changelog entries under `[X.Y.Z] - YYYY-MM-DD`.
3. Update `VERSION` and `native-app/webos/app/appinfo.json`; commit and push to `main`.
4. Create and push tag `vX.Y.Z` on that commit.
5. `release.yml` verifies `VERSION == tag`, cross-builds the release IPK and Homebrew
   manifests, and creates a draft GitHub release.
6. Verify `ipkHash.sha256`, `ipkSize`, `installedSize`, `ipkUrl` and the relative
   `fullDescriptionUrl` against the published assets using `tools/make-homebrew.sh`.
7. Publish the release. `releases/latest/download/apps.json` then serves the new release.
8. Merge `main` back into `preview`.

Never replace a published release asset with different bytes. Fix a broken release with the
next patch tag.

## Preview builds and channel

- Preview app id: `io.github.batjeciftci.openxcloud.preview`; title: `OpenXCloud Preview`.
  It installs beside the release app with separate `$HOME/conf` tokens and settings.
- Local command: `tools/build-webos.sh --preview [version]`. Omitted version uses the next
  patch after `VERSION` (`0.4.1` -> `0.4.2`); explicit numeric versions set the base.
  `PREVIEW_SUFFIX` overrides the UTC timestamp suffix.
- Preview builds stage the PREVIEW ribbon icons, logo and splash from
  `native-app/tools/preview/`. The in-app logo mark stays monochrome white; only the ribbon
  is coloured. Release assets, `appinfo.json`, `VERSION`, release manifests and release IPKs
  remain untouched.
- webOS only registers numeric app/package versions (`0.3.2`, not `0.3.2-preview`). Preview
  metadata keeps the numeric target version; the `-preview-...` suffix goes only in the IPK
  filename and on-screen watermark.
- Preview builds compile `XC_PREVIEW_BUILD=1`: placeholder profile/console identity for
  PII-free preview UI, preview-channel update checks and separate preview `conf/`.
- `tools/make-homebrew.sh` default mode validates and emits only the release id and rejects
  `.preview` IPKs. `--preview` accepts only preview IPKs, rejects release IPKs, uses the
  ribbon icon and emits `preview_full_description.html`.
- `.github/workflows/preview.yml` publishes on push to `preview` and manual dispatch. It
  builds with CI-only numeric version `<major>.<minor+1>.<GITHUB_RUN_NUMBER>` (current
  `0.4.1` -> `0.5.<run>`), suffix `preview-<run>-<short sha>`, and attaches the IPK,
  preview description, single manifest and `apps.json` (manifest last) to the rolling
  `preview` GitHub prerelease. This tag is not `v*`, not `releases/latest`, and never touches
  release metadata.
- Testers add
  `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json` as a
  second Homebrew custom repo. The CI version sorts above local next-patch previews and is
  monotonic for updates. The rolling prerelease is development content, not immutable.
- Authoritative/reference screenshots use live TV data with PII removed or masked. Preview
  placeholder captures and host fixture renders are development checks only; see
  [`DIAGNOSTICS.md`](DIAGNOSTICS.md).

## Update strategy

- Distribution uses the webOS Homebrew repository (`apps.json`, `type: native`,
  `rootRequired: false`).
- Release manifest fields: `version`, `ipkUrl`, `ipkHash.sha256`, `ipkSize`, `installedSize`,
  `iconUri`, `sourceUrl` and `fullDescriptionUrl` must match the published release assets.
- In-app updates are notify-only. Manual Check for updates reads the fixed manifest for the
  installed channel and compares strict numeric versions. Release builds select only
  `io.github.batjeciftci.openxcloud` from the release manifest; preview builds select only
  `io.github.batjeciftci.openxcloud.preview` from the preview manifest. A newer build can open
  the validated release tag page (release) or the fixed preview release page (preview); it
  never downloads or installs.
- Automatic checks are always enabled in both channels (not disableable). They run at most once
  per session after Home is idle with no active stream/PiP, busy screen, overlay or dialog,
  never open a dialog and toast once per version.
- Update checks send no tokens, account data, device IDs or query secrets and never open
  URLs from remote JSON.
- Settings/tokens live in the app's `conf/`; settings format changes must remain backwards
  compatible within a major version.

## Changelog rules

Use [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Keep `[Unreleased]` and add
user-visible entries in the same PR. Move entries under the release version at release time;
do not rewrite historical sections. Write for users and TV installers, not implementation
detail.
