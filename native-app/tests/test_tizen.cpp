// Host tests for Tizen pure logic: EMSS sink policy, remote/gamepad mapping and OS capability
// thresholds. No Emscripten, SDL or Samsung headers are needed.
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "tizen/adapters/emss_media_sink_policy.hpp"
#include "tizen/adapters/tizen_http_policy.hpp"
#include "tizen/adapters/tizen_input_map.hpp"
#include "tizen/adapters/tizen_platform_info.hpp"

using namespace xs;
using namespace xs::tizen;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        g_checks++;                                                                          \
        if (!(cond)) {                                                                       \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        g_checks++;                                                                           \
        auto _a = (a);                                                                        \
        auto _b = (b);                                                                        \
        if (!(_a == _b)) {                                                                    \
            g_fail++;                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);            \
        }                                                                                     \
    } while (0)

static bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

static void test_emss_policy() {
    EmssMediaSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    CHECK(!p.source_open());
    CHECK(!p.take_keyframe_request());

    // Before the source opens, accepted video is rejected without advancing the gate.
    auto offer = p.offer_video(0, true, 1000);
    CHECK(offer.decision == EmssVideoDecision::DropNotOpen);
    CHECK_EQ(p.video_dropped_not_open(), uint64_t{1});
    CHECK_EQ(p.video_fed(), uint64_t{0});

    // Opening requires an IDR and arms one keyframe request.
    p.note_source_open();
    CHECK(p.source_open());
    CHECK(p.awaiting_keyframe());
    CHECK(p.keyframe_request_pending());
    CHECK_EQ(p.video_resync_requests(), uint64_t{1});
    CHECK(p.take_keyframe_request());
    CHECK(!p.take_keyframe_request());

    // Delta frames before the first IDR are dropped and re-arm the request once.
    offer = p.offer_video(0, false, 1000);
    CHECK(offer.decision == EmssVideoDecision::DropGate);
    CHECK_EQ(p.video_dropped_gate(), uint64_t{1});
    CHECK_EQ(p.video_resync_requests(), uint64_t{2});
    offer = p.offer_video(0, false, 1500);
    CHECK(offer.decision == EmssVideoDecision::DropGate);
    CHECK_EQ(p.video_dropped_gate(), uint64_t{2});
    // Already pending: a second delta does not double-count the arm.
    CHECK_EQ(p.video_resync_requests(), uint64_t{2});
    CHECK(p.take_keyframe_request());
    CHECK(!p.take_keyframe_request());

    // The first accepted keyframe clears the gate and starts monotonic timing.
    offer = p.offer_video(0, true, 1000);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(!p.awaiting_keyframe());
    CHECK(!p.keyframe_request_pending());
    CHECK(near(offer.timing.pts, 0.0));
    CHECK(near(offer.timing.dts, 0.0));
    CHECK(near(offer.timing.duration, 1.0 / 60.0));
    CHECK_EQ(p.video_fed(), uint64_t{1});

    // RTP delta sets duration; duplicate/backwards timestamps keep a positive duration.
    offer = p.offer_video(0, false, 2500);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(near(offer.timing.pts, 1.0 / 60.0));
    CHECK(near(offer.timing.duration, 1500.0 / 90000.0));
    offer = p.offer_video(0, false, 2500);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(offer.timing.pts > 1.0 / 60.0);
    CHECK(near(offer.timing.duration, 1500.0 / 90000.0));
    offer = p.offer_video(0, false, 1000);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(near(offer.timing.duration, 1500.0 / 90000.0));

    // RTP 32-bit wrap unwraps as a positive delta.
    EmssMediaSinkPolicy wrap;
    wrap.set_video_info(1920, 1080, 60);
    wrap.note_source_open();
    auto first = wrap.offer_video(0, true, 0xFFFFFF00u);
    CHECK(first.decision == EmssVideoDecision::Accept);
    auto wrapped = wrap.offer_video(0, false, 0x2228u);
    CHECK(wrapped.decision == EmssVideoDecision::Accept);
    CHECK(near(wrapped.timing.duration, 9000.0 / 90000.0));
    CHECK(near(wrapped.timing.pts, first.timing.pts + 1.0 / 60.0));

    // Pause epoch transition rejects stale pre-pause feeds and requires a fresh IDR.
    EmssMediaSinkPolicy epoch;
    epoch.note_source_open();
    CHECK(epoch.offer_video(0, true, 0).decision == EmssVideoDecision::Accept);
    epoch.set_feed_epoch(7);
    CHECK(epoch.awaiting_keyframe());
    CHECK(!epoch.feed_epoch_current(0));
    CHECK(epoch.offer_video(0, true, 3000).decision == EmssVideoDecision::DropEpoch);
    CHECK_EQ(epoch.video_dropped_epoch(), uint64_t{1});
    CHECK(epoch.offer_video(7, false, 3000).decision == EmssVideoDecision::DropGate);
    CHECK(epoch.take_keyframe_request());
    CHECK(epoch.offer_video(7, true, 3000).decision == EmssVideoDecision::Accept);

    // Background drops both video and audio, suppresses requests and needs an IDR on resume.
    EmssMediaSinkPolicy bg;
    bg.note_source_open();
    CHECK(bg.offer_video(0, true, 0).decision == EmssVideoDecision::Accept);
    bg.set_background(true);
    CHECK(bg.offer_video(0, false, 3000).decision == EmssVideoDecision::DropBackground);
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::DropBackground);
    CHECK_EQ(bg.video_dropped_background(), uint64_t{2});
    CHECK(!bg.take_keyframe_request());
    CHECK_EQ(bg.offer_audio(0, 960).decision, EmssAudioDecision::DropBackground);
    CHECK_EQ(bg.audio_dropped_background_samples(), uint64_t{960});
    bg.set_background(false);
    CHECK(bg.awaiting_keyframe());
    CHECK(bg.take_keyframe_request());
    CHECK(bg.offer_video(0, false, 3000).decision == EmssVideoDecision::DropGate);
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::Accept);

    // Decoder errors return to the IDR gate.
    bg.note_video_error();
    CHECK(bg.awaiting_keyframe());
    CHECK(bg.take_keyframe_request());
    CHECK_EQ(bg.video_errors(), uint64_t{1});
    CHECK(bg.offer_video(0, false, 3000).decision == EmssVideoDecision::DropGate);
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::Accept);

    // Source close also closes the video gate.
    bg.note_source_closed();
    CHECK(!bg.source_open());
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::DropNotOpen);

    // Audio offered before the EMSS source opens is dropped without advancing PTS.
    EmssMediaSinkPolicy closed_audio;
    CHECK(closed_audio.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);
    CHECK_EQ(closed_audio.audio_dropped_not_open_samples(), uint64_t{960});
    CHECK_EQ(closed_audio.audio_fed_samples(), uint64_t{0});
    CHECK(near(closed_audio.offer_audio(0, 480).timing.pts, 0.0));
    CHECK_EQ(closed_audio.audio_dropped_samples(), uint64_t{1440});
    closed_audio.note_source_open();
    auto first_open_audio = closed_audio.offer_audio(0, 960);
    CHECK(first_open_audio.decision == EmssAudioDecision::Accept);
    CHECK(near(first_open_audio.timing.pts, 0.0));
    CHECK_EQ(closed_audio.audio_fed_samples(), uint64_t{960});

    // Audio timing steps by samples at 48 kHz and rejects stale epochs/invalid sizes.
    EmssMediaSinkPolicy audio;
    audio.note_source_open();
    auto a0 = audio.offer_audio(0, 960);
    CHECK(a0.decision == EmssAudioDecision::Accept);
    CHECK(near(a0.timing.pts, 0.0));
    CHECK(near(a0.timing.dts, 0.0));
    CHECK(near(a0.timing.duration, 960.0 / 48000.0));
    auto a1 = audio.offer_audio(0, 480);
    CHECK(a1.decision == EmssAudioDecision::Accept);
    CHECK(near(a1.timing.pts, 960.0 / 48000.0));
    CHECK(near(a1.timing.duration, 480.0 / 48000.0));
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{1440});
    audio.set_feed_epoch(3);
    CHECK(audio.offer_audio(0, 960).decision == EmssAudioDecision::DropEpoch);
    CHECK_EQ(audio.audio_dropped_epoch_samples(), uint64_t{960});
    CHECK_EQ(audio.audio_dropped_samples(), uint64_t{960});
    CHECK(audio.offer_audio(3, 0).decision == EmssAudioDecision::DropInvalid);
    CHECK_EQ(audio.audio_invalid(), uint64_t{1});

    // Sink close/reopen resets the policy timeline, flags and counters for a fresh stream.
    {
        EmssMediaSinkPolicy reopen;
        reopen.set_video_info(1920, 1080, 60);
        reopen.note_source_open();
        CHECK(reopen.offer_video(0, true, 0).decision == EmssVideoDecision::Accept);
        CHECK(reopen.offer_audio(0, 960).decision == EmssAudioDecision::Accept);
        CHECK(reopen.video_fed() > 0);
        CHECK_EQ(reopen.audio_fed_samples(), uint64_t{960});
        reopen.reset();
        CHECK(!reopen.source_open());
        CHECK(!reopen.background());
        CHECK_EQ(reopen.video_fed(), uint64_t{0});
        CHECK_EQ(reopen.video_errors(), uint64_t{0});
        CHECK_EQ(reopen.audio_fed_samples(), uint64_t{0});
        CHECK_EQ(reopen.audio_dropped_samples(), uint64_t{0});
        CHECK_EQ(reopen.audio_dropped_not_open_samples(), uint64_t{0});
        CHECK(reopen.awaiting_keyframe());
        CHECK(reopen.offer_video(0, true, 0).decision == EmssVideoDecision::DropNotOpen);
        CHECK(reopen.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);
        reopen.set_video_info(1920, 1080, 60);
        reopen.note_source_open();
        const auto fresh_video = reopen.offer_video(0, true, 0);
        CHECK(fresh_video.decision == EmssVideoDecision::Accept);
        CHECK(near(fresh_video.timing.pts, 0.0));
        const auto fresh_audio = reopen.offer_audio(0, 960);
        CHECK(fresh_audio.decision == EmssAudioDecision::Accept);
        CHECK(near(fresh_audio.timing.pts, 0.0));
    }

    // Saturation helper keeps counters bounded.
    uint64_t value = 0;
    EmssMediaSinkPolicy::add_bounded(value, 7, 10);
    CHECK_EQ(value, uint64_t{7});
    EmssMediaSinkPolicy::add_bounded(value, 9, 10);
    CHECK_EQ(value, uint64_t{10});
    EmssMediaSinkPolicy::add_bounded(value, 1, 10);
    CHECK_EQ(value, uint64_t{10});

    p.reset();
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK_EQ(p.video_errors(), uint64_t{0});
    CHECK(!p.source_open());
    CHECK(!p.background());
}

static void test_input_map() {
    CHECK(map_key(kKeyReturn) == UiAction::Back);
    CHECK(map_key(kKeyExit) == UiAction::Exit);
    CHECK(map_key(kKeyBackspace) == UiAction::Back);
    CHECK(map_key(kKeyEscape) == UiAction::Back);
    CHECK(map_key(kKeyEnter) == UiAction::Confirm);
    CHECK(map_key(kKeyUp) == UiAction::Up);
    CHECK(map_key(kKeyDown) == UiAction::Down);
    CHECK(map_key(kKeyLeft) == UiAction::Left);
    CHECK(map_key(kKeyRight) == UiAction::Right);
    CHECK(map_key(kKeyInfo) == UiAction::Menu);
    CHECK(map_key(kKeyColorF0Red) == UiAction::None);
    CHECK(map_key(kKeyMediaPlayPause) == UiAction::None);
    CHECK(map_key(0) == UiAction::None);

    // Numeric DOM keyCodes 37-40 map to arrows only when the SDL scan code is unknown
    // (synthetic Tizen keys). Printable ASCII keys use real scan codes and never collide.
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 37) == UiAction::Left);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 38) == UiAction::Up);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 39) == UiAction::Right);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 40) == UiAction::Down);
    CHECK(map_key_with_scancode(kSdlScancode5, 37) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancodeA, 38) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancode5, 39) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancodeA, 40) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancodeLeft, 0) == UiAction::Left);
    CHECK(map_key_with_scancode(kSdlScancodeRight, 0) == UiAction::Right);
    CHECK(map_key_with_scancode(kSdlScancodeUp, 0) == UiAction::Up);
    CHECK(map_key_with_scancode(kSdlScancodeDown, 0) == UiAction::Down);
    CHECK(map_key_with_scancode(kSdlScancodeReturn, 0) == UiAction::Confirm);
    CHECK(map_key_with_scancode(kSdlScancodeKPEnter, 0) == UiAction::Confirm);
    CHECK(map_key_with_scancode(kSdlScancodeEscape, 0) == UiAction::Back);
    CHECK(map_key_with_scancode(kSdlScancodeBackspace, 0) == UiAction::Back);
    CHECK(map_key_with_scancode(kSdlScancodeACBack, 0) == UiAction::Back);
    CHECK(map_key_with_scancode(kSdlScancodeMenu, 0) == UiAction::Menu);
    CHECK(map_key_with_scancode(kSdlScancodeApplication, 0) == UiAction::Menu);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, kKeyReturn) == UiAction::Back);

    CHECK_EQ(map_stream_pad_key(kKeyEnter), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key(kKeyColorF1Green), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key(kKeyReturn), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyBackspace), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyEscape), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyColorF0Red), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyColorF3Blue), GamepadButton::kX);
    CHECK_EQ(map_stream_pad_key(kKeyColorF2Yellow), GamepadButton::kY);
    CHECK_EQ(map_stream_pad_key(kKeyUp), GamepadButton::kUp);
    CHECK_EQ(map_stream_pad_key(kKeyDown), GamepadButton::kDown);
    CHECK_EQ(map_stream_pad_key(kKeyLeft), GamepadButton::kLeft);
    CHECK_EQ(map_stream_pad_key(kKeyRight), GamepadButton::kRight);
    CHECK_EQ(map_stream_pad_key(kKeyMediaPlayPause), GamepadButton::kMenu);
    CHECK_EQ(map_stream_pad_key(kKeyInfo), uint16_t{0});
    CHECK_EQ(map_stream_pad_key(kKeyExit), uint16_t{0});
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeUnknown, kKeyColorF1Green), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeUnknown, 37), GamepadButton::kLeft);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancode5, 37), uint16_t{0});
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeA, 38), uint16_t{0});
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeUp, 0), GamepadButton::kUp);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeReturn, 0), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeEscape, 0), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeMenu, 0), GamepadButton::kMenu);

    CHECK(is_stream_menu_key(kKeyExit));
    CHECK(is_stream_menu_key(kKeyInfo));
    CHECK(!is_stream_menu_key(kKeyReturn));
    CHECK(!is_stream_menu_key(kKeyEnter));

    CHECK(looks_playstation("Wireless Controller (STANDARD GAMEPAD Vendor: 054c Product: 09cc)"));
    CHECK(looks_playstation("Sony DualSense"));
    CHECK(looks_playstation("DualShock 4"));
    CHECK(!looks_playstation("Xbox Wireless Controller"));
    CHECK(!looks_playstation("Standard Gamepad"));

    W3cGamepad empty;
    GamepadState none = map_w3c_gamepad(empty);
    CHECK_EQ(none.buttons, uint16_t{0});
    CHECK_EQ(none.lx, int16_t{0});

    W3cGamepad pad;
    pad.present = true;
    pad.standard_mapping = true;
    pad.axes[0] = 1.0f;
    pad.axes[1] = -0.5f;
    pad.axes[2] = -1.0f;
    pad.axes[3] = 0.25f;
    for (int i = 0; i < kW3cButtonCount; i++) pad.buttons[i] = 1.0f;
    pad.buttons[6] = 0.5f;
    pad.buttons[7] = 1.0f;
    GamepadState all = map_w3c_gamepad(pad);
    CHECK_EQ(all.buttons,
             uint16_t{GamepadButton::kA | GamepadButton::kB | GamepadButton::kX | GamepadButton::kY |
                      GamepadButton::kLB | GamepadButton::kRB | GamepadButton::kView |
                      GamepadButton::kMenu | GamepadButton::kLS | GamepadButton::kRS |
                      GamepadButton::kUp | GamepadButton::kDown | GamepadButton::kLeft |
                      GamepadButton::kRight | GamepadButton::kGuide});
    CHECK_EQ(all.lx, int16_t{32767});
    CHECK_EQ(all.ly, int16_t{16384});
    CHECK_EQ(all.rx, int16_t{-32767});
    CHECK_EQ(all.ry, int16_t{-8192});
    CHECK_EQ(all.lt, uint16_t{32768});
    CHECK_EQ(all.rt, uint16_t{65535});

    // Deadzone 0 keeps raw axes; a 50% radial deadzone rejects the small stick.
    W3cGamepad small;
    small.present = true;
    small.standard_mapping = true;
    small.axes[0] = 0.2f;
    GamepadState raw = map_w3c_gamepad(small, 0);
    CHECK_EQ(raw.lx, int16_t{6553});
    GamepadState dead = map_w3c_gamepad(small, 50);
    CHECK_EQ(dead.lx, int16_t{0});

    W3cGamepad nonstandard = pad;
    nonstandard.standard_mapping = false;
    GamepadState rejected = map_w3c_gamepad(nonstandard);
    CHECK_EQ(rejected.buttons, uint16_t{0});
    CHECK_EQ(rejected.lx, int16_t{0});
}

static void test_platform_info() {
    TizenVersion v;
    CHECK(parse_tizen_version("5.5", v));
    CHECK_EQ(v.major, 5);
    CHECK_EQ(v.minor, 5);
    CHECK(parse_tizen_version("6.0", v));
    CHECK_EQ(v.major, 6);
    CHECK_EQ(v.minor, 0);
    CHECK(parse_tizen_version("6.5", v));
    CHECK_EQ(v.major, 6);
    CHECK_EQ(v.minor, 5);
    CHECK(parse_tizen_version("8.0", v));
    CHECK_EQ(v.major, 8);
    CHECK(parse_tizen_version("Tizen 6.5 (abc)", v));
    CHECK_EQ(v.major, 6);
    CHECK_EQ(v.minor, 5);
    CHECK(parse_tizen_version("8.0.1", v));
    CHECK_EQ(v.major, 8);
    CHECK_EQ(v.minor, 0);
    CHECK(parse_tizen_version("10.0", v));
    CHECK_EQ(v.major, 10);
    CHECK(!parse_tizen_version("", v));
    CHECK(!parse_tizen_version("Tizen", v));
    CHECK(!parse_tizen_version("5", v));
    CHECK(!parse_tizen_version("5.", v));
    CHECK(!parse_tizen_version("5.x", v));
    CHECK(!parse_tizen_version("0.0", v));

    CHECK(!tizen_version_supported({5, 4}));
    CHECK(!tizen_version_supported({4, 10}));
    CHECK(tizen_version_supported({5, 5}));
    CHECK(tizen_version_supported({6, 0}));
    CHECK(tizen_version_supported({8, 0}));

    auto c55 = tizen_capabilities({5, 5});
    CHECK(c55.modern_decoder);
    CHECK(c55.supports_fluid_motion);
    CHECK(c55.supports_rumble);
    CHECK(!c55.exclusive_gamepad_hint);
    CHECK(!c55.in_app_bluetooth_pairing);
    CHECK(!c55.list_paired_bluetooth);
    CHECK(c55.supports_remote_exit_menu);
    auto c64 = tizen_capabilities({6, 4});
    CHECK(c64.modern_decoder);
    CHECK(c64.supports_fluid_motion);
    CHECK(c64.supports_rumble);
    CHECK(!c64.exclusive_gamepad_hint);
    auto c65 = tizen_capabilities({6, 5});
    CHECK(c65.modern_decoder);
    CHECK(c65.supports_fluid_motion);
    CHECK(c65.supports_rumble);
    CHECK(c65.exclusive_gamepad_hint);
    auto c80 = tizen_capabilities({8, 0});
    CHECK(c80.modern_decoder);
    CHECK(c80.supports_fluid_motion);
    CHECK(c80.supports_rumble);
    CHECK(c80.exclusive_gamepad_hint);
    CHECK(!c80.in_app_bluetooth_pairing);
    auto c54 = tizen_capabilities({5, 4});
    CHECK(!c54.modern_decoder);
    CHECK(!c54.supports_fluid_motion);
    CHECK(!c54.supports_rumble);
    CHECK(!c54.exclusive_gamepad_hint);

    auto parsed = parse_tizen_capabilities("Tizen 6.5");
    CHECK(parsed.modern_decoder);
    CHECK(parsed.exclusive_gamepad_hint);
    auto fallback = parse_tizen_capabilities("unknown");
    CHECK(fallback.modern_decoder);
    CHECK(!fallback.exclusive_gamepad_hint);
}

static void test_http_policy() {
    // RFC 3986 encoding preserves unreserved characters and percent-encodes everything else uppercase.
    CHECK_EQ(url_encode_rfc3986("AZaz09-._~"), std::string("AZaz09-._~"));
    CHECK_EQ(url_encode_rfc3986("hello world+a/b=c&d"), std::string("hello%20world%2Ba%2Fb%3Dc%26d"));
    CHECK_EQ(url_encode_rfc3986(std::string("\x00\x7f\xff", 3)), std::string("%00%7F%FF"));
    CHECK_EQ(url_encode_rfc3986("urn:ietf:params:oauth:grant-type:device_code"),
             std::string("urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code"));

    std::map<std::string, std::string> fields = {
        {"client_id", "abc-123"},
        {"scope", "Xboxlive.signin offline_access"},
    };
    CHECK_EQ(encode_form_fields(fields),
             std::string("client_id=abc-123&scope=Xboxlive.signin%20offline_access"));

    // Forbidden headers are stripped case-insensitively; Xbox/API headers are preserved.
    CHECK(is_browser_forbidden_header("User-Agent"));
    CHECK(is_browser_forbidden_header("user-agent"));
    CHECK(is_browser_forbidden_header("ORIGIN"));
    CHECK(is_browser_forbidden_header("Referer"));
    CHECK(is_browser_forbidden_header("Host"));
    CHECK(is_browser_forbidden_header("connection"));
    CHECK(is_browser_forbidden_header("Content-Length"));
    CHECK(is_browser_forbidden_header("expect"));
    CHECK(!is_browser_forbidden_header("Authorization"));
    CHECK(!is_browser_forbidden_header("Content-Type"));
    CHECK(!is_browser_forbidden_header("Accept"));
    CHECK(!is_browser_forbidden_header("x-xbl-contract-version"));
    CHECK(!is_browser_forbidden_header("x-gssv-client"));
    CHECK(!is_browser_forbidden_header("Cache-Control"));
    CHECK(!is_browser_forbidden_header("skillplatform"));
    CHECK(!is_browser_forbidden_header("X-MS-Device-Info"));

    std::map<std::string, std::string> raw = {
        {"User-Agent", "Mozilla/5.0"},
        {"Origin", "https://www.xbox.com"},
        {"Referer", "https://www.xbox.com/"},
        {"host", "xhome.gssv-play-prod.xboxlive.com"},
        {"Connection", "close"},
        {"Content-Length", "42"},
        {"Expect", ""},
        {"Authorization", "Bearer tok"},
        {"Content-Type", "application/json"},
        {"Accept", "application/json"},
        {"x-xbl-contract-version", "2"},
        {"x-gssv-client", "XboxComBrowser"},
        {"Cache-Control", "no-store"},
        {"skillplatform", "RemoteManagement"},
        {"X-MS-Device-Info", "{}"},
    };
    const auto filtered = filter_browser_headers(raw);
    CHECK_EQ(filtered.size(), size_t{8});
    CHECK(filtered.count("User-Agent") == 0);
    CHECK(filtered.count("Origin") == 0);
    CHECK(filtered.count("Referer") == 0);
    CHECK(filtered.count("host") == 0);
    CHECK(filtered.count("Connection") == 0);
    CHECK(filtered.count("Content-Length") == 0);
    CHECK(filtered.count("Expect") == 0);
    CHECK_EQ(filtered.at("Authorization"), std::string("Bearer tok"));
    CHECK_EQ(filtered.at("Content-Type"), std::string("application/json"));
    CHECK_EQ(filtered.at("Accept"), std::string("application/json"));
    CHECK_EQ(filtered.at("x-xbl-contract-version"), std::string("2"));
    CHECK_EQ(filtered.at("x-gssv-client"), std::string("XboxComBrowser"));
    CHECK_EQ(filtered.at("Cache-Control"), std::string("no-store"));
    CHECK_EQ(filtered.at("skillplatform"), std::string("RemoteManagement"));
    CHECK_EQ(filtered.at("X-MS-Device-Info"), std::string("{}"));

    // 4 MiB response body cap.
    CHECK_EQ(kMaxHttpResponseBytes, size_t{4u * 1024u * 1024u});
    CHECK(response_size_allowed(0));
    CHECK(response_size_allowed(kMaxHttpResponseBytes));
    CHECK(!response_size_allowed(kMaxHttpResponseBytes + 1));
}

int main() {
    test_emss_policy();
    test_input_map();
    test_platform_info();
    test_http_policy();
    printf("tizen: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
