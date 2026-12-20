# License note

- **Project license:** MIT. Retained from the upstream fork,
  [TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV) (MIT, © 2026 TDGalea).
  The canonical license text is in [`LICENSE`](LICENSE) and must be kept in the repository
  and distributed with the IPK (`licenses/` in the installed app). Do not remove the
  original copyright line when adding project copyright notices.
- **Third-party components:** the app links/bundles third-party libraries with their own
  licenses (libdatachannel MPL-2.0 with usrsctp/libSRTP/plog, SS4S LGPL-3.0, SDL2 zlib,
  Opus BSD-3-Clause, curl MIT-style, OpenSSL Apache-2.0, nlohmann/json MIT,
  stb MIT/public domain, QR Code generator MIT, GCC runtime GPL-3.0 with runtime exception).
  The authoritative list and license texts are in `native-app/THIRD_PARTY_NOTICES.md` and
  `native-app/licenses/`, and must be shipped inside the IPK.
- **LGPL (SS4S) compliance:** complete corresponding source and build scripts are in this
  repository; `native-app/tools/fetch-deps.sh` and `build-deps.sh` rebuild the bundled
  SS4S modules. Keep that path working for every release.
- **Fonts/icons:** no third-party fonts are bundled (the app uses TV system fonts). New
  icons/sound assets must be original or licensed for redistribution; record them in
  `THIRD_PARTY_NOTICES.md`.
- **Contributions:** by submitting a pull request you agree your contribution is licensed
  under the repository's MIT license.
- **Trademarks:** the MIT license does not grant rights to the Microsoft Xbox/xCloud or LG
  webOS names or logos; see [`brand/README.md`](brand/README.md) for naming and asset rules.
