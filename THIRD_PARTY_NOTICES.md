# Third-party notices

xbStreamTV's own code is MIT-licensed (see `LICENSE`). The TV package also contains the
components below; their licence texts are in `licenses/` (in the repository and in the
installed app).

| Component | Licence | Used as | Source |
|---|---|---|---|
| libdatachannel (v0.25.0, with libjuice) | MPL-2.0 | WebRTC, linked statically | https://github.com/paullouisageneau/libdatachannel |
| usrsctp | BSD-3-Clause | SCTP for libdatachannel | https://github.com/sctplab/usrsctp |
| libSRTP | BSD-3-Clause | SRTP for libdatachannel | https://github.com/cisco/libsrtp |
| plog | MIT | logging in libdatachannel | https://github.com/SergiusTheBest/plog |
| nlohmann/json | MIT | JSON | https://github.com/nlohmann/json |
| SS4S | LGPL-3.0 | A/V output on webOS (static core + `ss4s-ndl-webos4.so`) | https://github.com/mariotaku/ss4s |
| SDL2 (2.30.12: webosbrew SDL-webOS, Tizen Emscripten port, Android NDK) | zlib | window, input and Android audio (`libSDL2`) | https://github.com/libsdl-org/SDL |
| Opus (v1.5.2) | BSD-3-Clause | audio decoding, linked statically | https://opus-codec.org |
| curl (8.12.1 on Android; SDK on webOS/Tizen) | curl (MIT-style) | HTTPS, `libcurl` | https://curl.se |
| OpenSSL 3 (3.5.10 LTS on Android; SDK on webOS/Tizen) | Apache-2.0 | TLS, `libssl`/`libcrypto` | https://www.openssl.org |
| stb_truetype, stb_image | MIT / public domain | text and image rendering | https://github.com/nothings/stb |
| QR Code generator (v1.8.0) | MIT | sign-in QR code | https://www.nayuki.io/page/qr-code-generator-library |
| GCC / LLVM runtime (`libstdc++`, `libgcc`, `libc++_shared`) | GPL-3.0 with GCC Runtime Exception / Apache-2.0 with LLVM Exception | C++ runtime | https://gcc.gnu.org / https://llvm.org |
| DejaVu Sans (Tizen WASM and Android APK bundles) | Bitstream Vera / DejaVu public domain | UI fallback font in Tizen WGT and Android APK | https://dejavu-fonts.github.io/ |
| Mozilla CA certificate store | MPL-2.0 | Bundled `ca-certificates.crt` TLS roots for webOS, Tizen and Android | https://www.mozilla.org/en-US/about/governance/policies/security-group/certs/ |
| Microsoft Fluent UI System Icons | MIT | 29 pre-rasterized 96x96 monochrome UI chrome icons (`adapters/ui/sdl/fluent_icons_data.cpp`) | https://github.com/microsoft/fluentui-system-icons |

**LGPL (SS4S):** the complete source of xbStreamTV and the build scripts are in this
repository, so the app can be rebuilt against a modified SS4S (`tools/fetch-deps.sh`, then
the build steps in the README). `licenses/GPL-3.0.txt` accompanies the LGPL-3.0 text, which
builds on it.

**MPL-2.0 (libdatachannel, libjuice):** built from upstream v0.25.0 with local patches
shipped in `native-app/patches/` (cross-platform CS0 DSCP default, ICE STUN RTT accessor,
2 MiB UDP socket buffer preference, and Android API 24+ runtime `getifaddrs` lookup) and
`native-app/tizen/patches/` (Emscripten 1.39.4.7 compatibility); upstream sources are at
the links above and full patch sources are in this repository.

**Fonts:** webOS builds use the fonts already installed on the TV. The Tizen WASM bundle
preloads DejaVu Sans because the Emscripten virtual filesystem has no TV font directory
(see `licenses/dejavu-fonts.txt`).

## Acknowledgements

The Xbox sign-in and streaming protocol implementation follows the open-source work of
[unknownskl](https://github.com/unknownskl), [Greenlight](https://github.com/unknownskl/greenlight),
[xbox-xcloud-player](https://github.com/unknownskl/xbox-xcloud-player) and
[xal-node](https://github.com/unknownskl/xal-node) (MIT), whose public client ID is used for
sign-in. Hardware playback on webOS follows [Moonlight for webOS](https://github.com/mariotaku/moonlight-tv).

xbStreamTV is not affiliated with or endorsed by Microsoft. Xbox is a trademark of the
Microsoft group of companies.
