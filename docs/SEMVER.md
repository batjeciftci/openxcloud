# Versioning and release policy

This project follows [Semantic Versioning 2.0.0](https://semver.org/) once the first public
release is cut. The machine-readable version lives in [`VERSION`](../VERSION) (root, currently
`0.3.1`; the public pre-release line started at `0.1.0`, and `1.0.0` is the first stable
release).

## 1. Version line

- **0.x pre-releases until legacy hardware is verified.** Prototype builds used internal
  versions `0.1.0` … `1.3.0` (never published); the public pre-release line restarts at
  `0.1.0`.
- **1.0.0 is the first stable public release.** It is cut only when all exit criteria hold:
  1. Legacy webOS 4 hardware (LG 55SM8600PLA, webOS 4.10.2) verified end to end: install,
     sign-in, catalog load, cloud stream, Remote Play stream, remote + controller input,
     settings persistence.
  2. Modern webOS (LG OLED65G45LW, webOS 11.2.0, `ndl-webos5`) re-verified with the release
     build: install, sign-in, catalog, cloud stream, console stream, controller input.
  3. Host test suite green (`native-app/tests/run-host-tests.sh`) and CI green.
  4. Homebrew manifest has real URLs (no `github.com/batjeciftci/openxcloud`), matching `ipkHash`/`ipkSize`,
     and the IPK is downloadable.
  5. No open P0/P1 bugs; i18n strings and changelog complete.
- **Pre-1.0 compatibility:** `0.y` releases may break APIs, storage formats, and settings
  with a clear changelog note. After 1.0.0, normal SemVer applies.

## 2. SemVer rules

| Bump | When |
|---|---|
| **MAJOR** (`X.0.0`) | Incompatible user-visible or data-format change (settings/token schema not migrated, app id change, removed screens/settings, protocol contract break that drops support for existing webOS versions). |
| **MINOR** (`x.Y.0`) | New user-facing capability, new language, new platform, new setting, backwards-compatible model change. |
| **PATCH** (`x.y.Z`) | Bug fix, translation fix, asset/polish fix, dependency security bump, changed fallback behavior that does not add or remove features. |

Additional rules:

- Pre-release tags are `X.Y.Z-rc.N` (e.g. `v1.0.0-rc.1`); do not publish `-rc` builds to
  the Homebrew manifest unless explicitly marked as a prerelease testing channel.
- Build metadata (`+build`) is not used in release tags or `VERSION`.
- Bump the version once per release, never mid-feature. Feature PRs do not include version
  changes; maintainers bump at release time (see `CONTRIBUTING.md`).
- `VERSION`, the git tag (`vX.Y.Z`, with `v` prefix), `appinfo.json` `version`, IPK filename
  `<app-id>_<version>_<arch>.ipk`, and Homebrew manifest `version` must all agree without
  the `v` prefix.

## 3. Release process (tag-driven)

1. Confirm `main` is green and exit criteria (above) are met.
2. Update `CHANGELOG.md`: move `[Unreleased]` entries under `[X.Y.Z] - YYYY-MM-DD`.
3. Update `VERSION` and `native-app/webos/app/appinfo.json` (`version`).
4. Commit: `chore(release): vX.Y.Z`.
5. Tag: annotated/signed tag `vX.Y.Z` on that commit; push branch and tag. The tag push
   triggers the release workflow (`.github/workflows/release.yml`), which cross-builds
   the IPK and starts a **draft** GitHub release. Review and publish.
6. Build/CI computes `ipkHash.sha256`, `ipkSize`, `installedSize` and the versioned
   `ipkUrl` from the built IPK and writes the Homebrew manifest (`tools/make-homebrew.sh`),
   including the repository package's `fullDescriptionUrl` for `full_description.html`; verify
   `homebrew/apps.json` (and the published copy) against the release assets.
7. Publish the IPK + `apps.json` + `full_description.html` (and the single-app manifest).
   Verify the manifest hash and size against the downloaded asset and that the relative
   `fullDescriptionUrl` resolves beside the published `apps.json`.
8. Announce/update README status if needed.

Never re-upload or replace the asset of a published tag with different bytes. If the build
is broken, cut the next PATCH (e.g. `1.0.1`).

## 4. Local preview builds

- Local preview builds install side by side with the release app. Release keeps app id
  `io.github.batjeciftci.openxcloud`, title `OpenXCloud`, IPK filename
  `io.github.batjeciftci.openxcloud_<version>_arm.ipk`, release icons/splash and its Homebrew
  manifests. Preview uses app id `io.github.batjeciftci.openxcloud.preview`, title
  `OpenXCloud Preview`, icons with the diagonal PREVIEW badge from
  `native-app/tools/preview/`, and IPK filename
  `io.github.batjeciftci.openxcloud.preview_<version>_arm.ipk`. Only the staged
  `build/stage/appinfo.json` is patched with the preview id/title; release
  `native-app/webos/app/appinfo.json` and assets stay unchanged.
- webOS only registers apps whose `appinfo.json` and package `version` are numeric (for
  example `0.1.11`). A hyphenated value such as `0.1.11-preview` is rejected: the IPK may
  appear to install, but the app does not register or launch. Preview builds therefore keep
  the numeric `<version>` in appinfo/package metadata and in the IPK filename. Local preview
  builds use `native-app/tools/build-webos.sh --preview 0.1.11` (also accept `0.1.11
  --preview`, `PREVIEW_BUILD=1`, or the legacy `0.1.11-preview` argument, which is
  normalized). An empty positional version argument is rejected with usage (exit 2) instead
  of falling back to the repository `VERSION`; omit the argument to use `VERSION`. Preview
  builds compile with `XC_PREVIEW_BUILD=1` for placeholder profile and console identity,
  while real tokens/catalog requests still use the signed-in account.
- Preview builds are local-only and skip Homebrew manifest generation. The preview app id
  never reaches `homebrew/apps.json` or release manifests; `tools/make-homebrew.sh` validates
  the IPK filename plus the `appinfo.json`, `packageinfo.json` and control `Package` ids
  inside the IPK against the release app id `io.github.batjeciftci.openxcloud`, rejecting
  preview (`.preview`) or mismatched content even when the file is renamed. Do not publish a
  preview IPK through the Homebrew channel; use the normal release process with numeric
  versions only. Pre-release git tags (`X.Y.Z-rc.N`) are release-process labels, never the
  `appinfo.json` version.
- Preview app data is isolated under its own app directory (`$HOME/conf`): preview uses its
  own tokens/settings and does not copy release tokens; release data stays untouched. Sign in
  separately on the preview app or deliberately seed local test credentials into the preview
  `conf/`; never print secrets. Both release and preview IPKs ship `conf/` as `root:5000`
  mode `1770`. `native-app/tools/tv-install.sh` derives the app id from the IPK filename
  prefix, so the same install command handles release and preview packages.

## 5. Update strategy

- **Distribution channel:** the webOS Homebrew app repository (`apps.json`, `type: native`,
  `rootRequired: false`). Homebrew Channel compares `version` against the installed app and
  downloads `ipkUrl`; it verifies `ipkHash.sha256` and `ipkSize`, and loads the details page
  from the package-level `fullDescriptionUrl` (`full_description.html` beside `apps.json`).
- **Manifest fields to update on every release:**
  - `version` — must match `VERSION`/appinfo/IPK name;
  - `ipkUrl` — real HTTPS URL to the release asset (GitHub Releases URL or stable host),
    never a placeholder;
  - `ipkHash.sha256` — SHA-256 of the exact IPK bytes;
  - `ipkSize` — byte size of the IPK;
  - `installedSize` — sum of installed file sizes (from `make-homebrew.sh`);
  - `iconUri` / `sourceUrl` — hosted icon and repo URL;
  - `fullDescriptionUrl`: relative path to the hosted HTML description published beside
    `apps.json`; the single-app manifest stays manifest schema without this repository field.
- **In-app update checker:** notify only. The app never self-updates or downloads/installs an
  IPK; webOS/Homebrew Channel or manual IPK install still performs updates. Settings > Account >
  Check for updates runs one manual HTTPS GET of the fixed published Homebrew manifest
  (`https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json`), selects only
  the release package id `io.github.batjeciftci.openxcloud` and reads `manifest.version` (the
  preview package id and remote URLs are ignored). The pure version policy accepts strict
  numeric versions with an optional leading `v`, compares them component-wise (so `0.2.10` is
  newer than `0.2.9`), and ignores equal, lower, prerelease or malformed versions. The installed
  version comes from the build's `XC_APP_VERSION`. Manual Check for updates is user-initiated
  and shows a status dialog (up to date, update available with latest version and release page
  action, or error); the dialog can open only the release page URL built from the validated
  version (`https://github.com/batjeciftci/openxcloud/releases/tag/v<version>`) in the TV
  browser, or tells the user to update through Homebrew Channel when the browser cannot be
  launched. The optional Automatic update check setting defaults to off, persists in
  `settings.json` backward-compatibly, and is disabled in preview builds. When enabled it runs
  at most once per app session after Home is idle, only when no active streaming/PiP session,
  busy screen, overlay or dialog is present, and never retries automatically after a failure.
  Automatic checks never open a dialog; a newer release only shows a floating toast once per
  available version. The check sends no tokens, account data, device IDs, telemetry or query
  secrets and never opens a URL supplied by remote JSON. Settings/tokens live in the app's
  `conf/` and are preserved across IPK upgrades as long as the app id
  (`io.github.batjeciftci.openxcloud`) stays the same.
- **Storage compatibility:** token/settings JSON changes must be backward compatible within
  a MAJOR version (new fields read with defaults, unknown fields ignored). A change that
  cannot read old files without migration requires a MAJOR bump and a documented migration.
- **Pre-1.0:** update manifest on every public `0.y.z`/`1.0.0-rc.N` test release, but label
  prereleases as such in release notes; `ipkUrl` must still point at immutable assets.

## 6. Changelog rules

- Follow [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
- Always keep an `[Unreleased]` section; add entries in the same PR that changes behavior.
- Categories: `Added`, `Changed`, `Deprecated`, `Removed`, `Fixed`, `Security`.
- Write for users and TV installers (what changed on screen/install/update), not
  implementation detail. Reference issues/PRs where useful.
- At release: move `[Unreleased]` entries under the new version heading with the release
  date, update the compare links, and do not rewrite released sections afterwards.
- Release notes on GitHub = the version's changelog section plus IPK filename, SHA-256, and
  an upgrade note when the app id or storage format changed.
