# Project and repository naming

Checked 2026-12-15 (UTC). Not legal advice.

## Availability of `openxcloud`

GitHub has no public availability API, so this was checked with unauthenticated requests:

| Check | Result |
|---|---|
| `https://github.com/batjeciftci` (user/org page) | **404 — not taken** |
| `https://api.github.com/users/openxcloud` | 404 — not taken |
| `https://api.github.com/orgs/openxcloud` | 404 — not taken |
| `https://github.com/batjeciftci/openxcloud` | 404 — not taken |
| `https://registry.npmjs.org/openxcloud` | 404 — not taken |
| `https://pypi.org/pypi/openxcloud/json` | 404 — not taken |
| GitHub repository search for `openxcloud` | 3 repos, no exact `openxcloud` owner/repo |
| GitHub user search for `openxcloud` | 0 users |

**Finding: `openxcloud` is currently available as a GitHub username/org and as a repository
name, and is not used on npm or PyPI.** Availability is not a reservation: register the
username/org first. The search did surface unrelated, similarly named projects that we should
not be confused with:

- [`OpenCloudGaming/OpenXCloud`](https://github.com/OpenCloudGaming/OpenXCloud) (different owner; similar spelling)
- [`shyim/openxcloud`](https://github.com/shyim/openxcloud) (unrelated)

## Recommendation

- **GitHub org/user:** `openxcloud` (reserve it now).
- **Repository:** `openxcloud` → `github.com/batjeciftci/openxcloud`.
  Homebrew manifest repo, if separate: `openxcloud/homebrew` (or publish `apps.json` from this repo).
- **Product name:** **OpenXCloud** (display title, README title, release titles).
  `openxcloud` lowercase for package/repo/binary names.
- **Homebrew / webOS app identity** (first public pre-release 0.1.0, stable 1.0.0):
  - Recommended fresh identity: app id `io.github.batjeciftci.openxcloud`, title `OpenXCloud`,
    binary `bin/openxcloud`, artifact `io.github.batjeciftci.openxcloud_<version>_arm.ipk`,
    Homebrew `id: io.github.batjeciftci.openxcloud`.
  - Alternative if we want already-installed test TVs (G4 / 55SM8600) to keep receiving
    updates under the same identity: keep app id `com.xboxcloud.native`, title
    `Xbox Cloud Native`, binary `bin/xcloud-native` until a planned major migration.
    This is not recommended for a public release because of the trademark issue below.
  - Since this switches identity before the public release: there is no public install
    base yet, so there is no upgrade path to preserve. Document "uninstall old
    `com.xboxcloud.native`, install `io.github.batjeciftci.openxcloud`" in the release
    notes; existing settings/tokens in the old app's `conf/` are not migrated
    automatically.
- **Repository layout:** `.github/` and project docs live at the repository root;
  `native-app/` is the source tree (`core/`, `adapters/`, `app/`, `webos/`, `tools/`,
  `tests/`, `licenses/`).
  Legacy Chromium-kiosk and protocol-reference material is kept in local private notes,
  not in git.
- **Version:** reset the public version line to SemVer (`VERSION` = `0.1.0` for the first
  public pre-release; `1.0.0` is the first stable release; see [`SEMVER.md`](SEMVER.md)).

### Trademark note

"Xbox" and "xCloud" are Microsoft trademarks. For a public GitHub project and IPK:

- Do **not** use "Xbox" in the project name, app title, app id, icon, or logo.
- Use nominative wording only in descriptions, e.g. "plays Xbox Cloud Gaming streams on
  webOS" / "not affiliated with or endorsed by Microsoft or LG".
- Do not ship an icon derived from the Xbox or LG logos; keep the existing icons only as
  internal placeholders until replaced.
- Keep "not affiliated with Microsoft" in the README, manifest description, and About box.
- "OpenXCloud" still contains "XCloud"; if that is a concern, one of the C-themed names
  below avoids it. Confirm with maintainers before publishing.

## C-themed alternatives

"couch / cloud / console / C++" names, checked the same way on 2026-12-15:

| Candidate | GitHub page | Note |
|---|---|---|
| `couchcloud` | **404 — available** | couch + cloud; suggests living-room play |
| `cloudcabin` | **404 — available** | cozy cloud/console; no Xbox/xCloud term |
| `cloudcruiser` | **404 — available** | game/streaming tone |
| `cloudcrate` | not checked | crate/package wordplay, fits C++/Cargo |
| `cloudcradle` | not checked | |
| `cloudcast` | 200 — taken | |
| `clouddeck` | 200 — taken | |
| `cloudcove` | 200 — taken | |
| `cloudcrest` | 200 — taken | |
| `consolecloud` | 200 — taken | |
| `cloudnest` | 200 — taken | |
| `cloudvault` | 200 — taken | |

Preferred alternative if `openxcloud` is rejected: **`couchcloud`**, with repo/org
`couchcloud/couchcloud`, display name **CouchCloud**, binary `couchcloud`, app id
`com.couchcloud.tv`. Re-check availability immediately before registering; a 404 at check
time is not a reservation.
