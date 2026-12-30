// Host tests for the pure update checker, toast queue, manifest parser, settings persistence
// and update UI translations. No network, curl, threads or wall-clock calls.
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "homebrew_manifest.hpp"
#include "settings_store.hpp"
#include "i18n.hpp"
#include "application/background_policy.hpp"
#include "application/settings.hpp"
#include "application/toast.hpp"
#include "application/update_check.hpp"
#include "ports/update_port.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

namespace {

class FakeUpdatePort : public ports::UpdatePort {
public:
    std::string version;
    std::string release_notes;
    std::optional<DomainError> error;
    int calls = 0;

    Result<ports::LatestRelease> fetch_latest_release() override {
        calls++;
        if (error) return Result<ports::LatestRelease>::failure(*error);
        return ports::LatestRelease{version, release_notes};
    }
};

}  // namespace

static void test_version_parsing_and_compare() {
    using namespace application;
    CHECK(parse_version("0.2.1").has_value());
    CHECK(parse_version("v0.2.1").has_value());
    CHECK(parse_version("  V1.2.3  ").has_value());
    CHECK(!parse_version("").has_value());
    CHECK(!parse_version("v").has_value());
    CHECK(!parse_version("0.2.1-rc.1").has_value());
    CHECK(!parse_version("0.2.1+build").has_value());
    CHECK(!parse_version("0.2.").has_value());
    CHECK(!parse_version(".2.1").has_value());
    CHECK(!parse_version("0..1").has_value());
    CHECK(!parse_version("0.2.x").has_value());
    CHECK(!parse_version("vv0.2.1").has_value());
    CHECK(!parse_version("0.02.1").has_value());
    CHECK(!parse_version("0.2000000000.1").has_value());
    const auto two_part = parse_version("0.2");
    CHECK(two_part.has_value());
    if (two_part) CHECK_EQ(two_part->parts.size(), size_t{2});

    CHECK(is_newer_version("0.2.1", "0.2.2"));
    CHECK(is_newer_version("0.2.9", "0.2.10"));
    CHECK(is_newer_version("0.2.1", "0.3.0"));
    CHECK(is_newer_version("0.2.1", "1.0.0"));
    CHECK(is_newer_version("0.2.1", "v0.2.2"));
    CHECK(!is_newer_version("0.2.10", "0.2.9"));
    CHECK(!is_newer_version("0.2.1", "0.2.1"));
    CHECK(!is_newer_version("0.2.1", "0.2.1.0"));
    CHECK(!is_newer_version("0.2.1", "0.2.2-rc.1"));
    CHECK(!is_newer_version("0.2.1", "latest"));
    CHECK(!is_newer_version("dev", "0.2.2"));
    CHECK(is_newer_version("0.2", "0.2.0.1"));
    CHECK(!is_newer_version("0.2", "0.2.0"));

    CHECK_EQ(canonical_version(*parse_version("v0.2.10")), std::string("0.2.10"));
    CHECK_EQ(std::string(release_page_url("v0.2.10")),
             std::string("https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10"));
    CHECK_EQ(std::string(release_page_url("0.2.2")),
             std::string("https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.2"));
    CHECK(release_page_url("0.2.2-rc.1").empty());
    CHECK(release_page_url("javascript:alert(1)").empty());
    CHECK(release_page_url("0.2.2/x").empty());
    CHECK(is_release_page_url("https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10"));
    CHECK(!is_release_page_url("https://evil.example/batjeciftci/openxcloud/releases/tag/v0.2.10"));
    CHECK(!is_release_page_url("http://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10"));
    CHECK(!is_release_page_url("https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10?x=1"));
    CHECK(!is_release_page_url("https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.02"));
    const std::string preview_page = "https://github.com/batjeciftci/openxcloud/releases/tag/preview";
    CHECK_EQ(release_page_url("0.4.3", ports::UpdateChannel::Preview), preview_page);
    CHECK(release_page_url("bad", ports::UpdateChannel::Preview).empty());
    CHECK(is_release_page_url(preview_page));
    CHECK(!is_release_page_url(preview_page + "/extra"));
}

static void test_update_decisions_and_port_mapping() {
    using namespace application;
    auto newer = evaluate_update("0.2.1", "0.2.10");
    CHECK(newer.status == UpdateCheckStatus::Available);
    CHECK(newer.available());
    CHECK(newer.ok());
    CHECK_EQ(newer.info.current_version, std::string("0.2.1"));
    CHECK_EQ(newer.info.latest_version, std::string("0.2.10"));
    CHECK_EQ(newer.info.release_url,
             std::string("https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10"));

    const std::string preview_page = "https://github.com/batjeciftci/openxcloud/releases/tag/preview";
    auto preview_newer = evaluate_update("0.4.2", "0.4.3", ports::UpdateChannel::Preview);
    CHECK(preview_newer.status == UpdateCheckStatus::Available);
    CHECK_EQ(preview_newer.info.latest_version, std::string("0.4.3"));
    CHECK_EQ(preview_newer.info.release_url, preview_page);

    auto same = evaluate_update("0.2.1", "v0.2.1");
    CHECK(same.status == UpdateCheckStatus::UpToDate);
    CHECK(same.ok());
    CHECK(!same.available());
    CHECK_EQ(same.info.latest_version, std::string("0.2.1"));
    CHECK(same.info.release_url.empty());

    auto older = evaluate_update("0.2.10", "0.2.9");
    CHECK(older.status == UpdateCheckStatus::UpToDate);

    auto invalid_latest = evaluate_update("0.2.1", "0.2.2-rc.1");
    CHECK(invalid_latest.status == UpdateCheckStatus::Invalid);
    CHECK(!invalid_latest.ok());
    CHECK_EQ(invalid_latest.error_code, std::string("update.invalid_version"));

    auto invalid_current = evaluate_update("dev", "0.2.2");
    CHECK(invalid_current.status == UpdateCheckStatus::Invalid);
    CHECK_EQ(invalid_current.error_code, std::string("update.invalid_current"));

    FakeUpdatePort port;
    port.version = "0.2.2";
    port.release_notes = "  - Faster <b>startup</b>\n\n  - Fixed https://example.com/issue  ";
    auto ok = check_for_update(port, "0.2.1");
    CHECK(ok.status == UpdateCheckStatus::Available);
    CHECK_EQ(ok.info.release_notes, std::string("- Faster startup\n- Fixed"));
    CHECK_EQ(port.calls, 1);

    auto up_to_date_notes = evaluate_update("0.2.2", "0.2.2", ports::UpdateChannel::Release, "Ignored");
    CHECK(up_to_date_notes.status == UpdateCheckStatus::UpToDate);
    CHECK(up_to_date_notes.info.release_notes.empty());

    FakeUpdatePort preview_port;
    preview_port.version = "0.4.3";
    auto preview_ok = check_for_update(preview_port, "0.4.2", ports::UpdateChannel::Preview);
    CHECK(preview_ok.status == UpdateCheckStatus::Available);
    CHECK_EQ(preview_ok.info.release_url, preview_page);

    FakeUpdatePort network;
    network.error = DomainError{"update.network", "update.network"};
    auto failed = check_for_update(network, "0.2.1");
    CHECK(failed.status == UpdateCheckStatus::Error);
    CHECK_EQ(failed.error_code, std::string("update.network"));
    CHECK(!failed.ok());

    FakeUpdatePort skipped;
    skipped.version = "0.2.2";
    auto bad_current = check_for_update(skipped, "dev");
    CHECK(bad_current.status == UpdateCheckStatus::Invalid);
    CHECK_EQ(skipped.calls, 0);
}

static void test_auto_check_gate() {
    using namespace application;
    UpdateAutoCheckGate gate;
    gate.home_screen = true;
    gate.home_idle = true;
    CHECK(should_start_auto_update_check(gate));

    auto attempted = gate;
    attempted.already_attempted = true;
    CHECK(!should_start_auto_update_check(attempted));
    auto in_flight = gate;
    in_flight.check_in_flight = true;
    CHECK(!should_start_auto_update_check(in_flight));
    auto not_home = gate;
    not_home.home_screen = false;
    CHECK(!should_start_auto_update_check(not_home));
    auto busy = gate;
    busy.home_idle = false;
    CHECK(!should_start_auto_update_check(busy));
    auto modal = gate;
    modal.modal_or_overlay = true;
    CHECK(!should_start_auto_update_check(modal));
    auto streaming = gate;
    streaming.streaming_or_busy = true;
    CHECK(!should_start_auto_update_check(streaming));
    auto active_session = gate;
    active_session.active_session = true;
    CHECK(!should_start_auto_update_check(active_session));

    // Signed-out SignIn screen allows the once-per-session check even while Auth polling keeps
    // worker busy (home_idle == false), but remains blocked on overlays, busy/BootIntro or sessions.
    UpdateAutoCheckGate signin;
    signin.signin_screen = true;
    signin.home_idle = false;
    CHECK(should_start_auto_update_check(signin));
    auto signin_attempted = signin;
    signin_attempted.already_attempted = true;
    CHECK(!should_start_auto_update_check(signin_attempted));
    auto signin_in_flight = signin;
    signin_in_flight.check_in_flight = true;
    CHECK(!should_start_auto_update_check(signin_in_flight));
    auto signin_modal = signin;
    signin_modal.modal_or_overlay = true;
    CHECK(!should_start_auto_update_check(signin_modal));
    auto signin_busy = signin;
    signin_busy.streaming_or_busy = true;
    CHECK(!should_start_auto_update_check(signin_busy));
    auto signin_session = signin;
    signin_session.active_session = true;
    CHECK(!should_start_auto_update_check(signin_session));
}

static void test_compact_release_notes() {
    using namespace application;
    CHECK(compact_release_notes("").empty());
    CHECK(compact_release_notes("   <b>  </b> \n\t https://example.com/a  ").empty());
    CHECK_EQ(compact_release_notes("  Hello   <script>alert(1)</script>  world\r\n\r\n  - Next\titem "),
             std::string("Hello alert(1) world\n- Next item"));
    CHECK_EQ(compact_release_notes("Fix \x01" "audio\x7F glitch\xC2\x85 \xE2\x80\x94 smoother stream"),
             std::string("Fix audio glitch - smoother stream"));
    CHECK_EQ(compact_release_notes("See HTTP://evil.example/x?a=1 and https://evil.example/y now"),
             std::string("See and now"));
    CHECK_EQ(compact_release_notes("Unclosed <img src=x"), std::string("Unclosed"));
    // Truncation respects UTF-8 multi-byte codepoint boundaries (each 'é' is 2 bytes).
    const std::string utf8 = "café résumé naïve";
    const std::string trunc = compact_release_notes(utf8, 8);
    CHECK_EQ(trunc, std::string("café..."));
    CHECK_EQ(compact_release_notes("ab\xC3\xA9", 3), std::string("ab\xC3\xA9"));
    CHECK_EQ(compact_release_notes("ab\xC3\xA9" "cd", 4), std::string("a..."));
    CHECK(compact_release_notes("abcdef", 0).empty());
    CHECK_EQ(compact_release_notes("abcdef", 3), std::string("abc"));
    CHECK(compact_release_notes(std::string(300, 'x')).size() == kMaxReleaseNotesChars);
}

static void test_manual_update_gate() {
    using namespace application;
    UpdateCheckGate gate;
    CHECK(!update_check_blocked_during_session(gate));
    CHECK(should_start_manual_update_check(gate));

    auto in_flight = gate;
    in_flight.check_in_flight = true;
    CHECK(!should_start_manual_update_check(in_flight));
    CHECK(!update_check_blocked_during_session(in_flight));

    auto streaming = gate;
    streaming.active_session = true;
    CHECK(update_check_blocked_during_session(streaming));
    CHECK(!should_start_manual_update_check(streaming));

    auto busy = gate;
    busy.streaming_or_busy = true;
    CHECK(update_check_blocked_during_session(busy));
    CHECK(!should_start_manual_update_check(busy));

    auto hidden = gate;
    hidden.app_backgrounded = true;
    CHECK(update_check_blocked_during_session(hidden));
    CHECK(!should_start_manual_update_check(hidden));
}

static void test_toast_queue() {
    using namespace application;
    ToastState state;
    CHECK(state.empty());
    CHECK(state.push("update:0.2.2", "Update 0.2.2 available", 1000));
    CHECK_EQ(state.size(), 1);
    CHECK(!state.push("update:0.2.2", "Update 0.2.2 available", 1500));  // dedupe
    CHECK_EQ(state.size(), 1);
    CHECK_EQ(state.entries()[0].remaining_ms, kToastInfoTtlMs);  // refreshed by duplicate push

    // TTL runs only while visible.
    state.advance(2000, true);  // elapsed 500 from 1500 -> 4500
    CHECK_EQ(state.entries()[0].remaining_ms, int64_t(4500));
    state.advance(4000, false);  // hidden: paused, no expiry
    CHECK_EQ(state.entries()[0].remaining_ms, int64_t(4500));
    state.advance(9000, false);  // still hidden
    CHECK_EQ(state.size(), 1);
    CHECK_EQ(state.entries()[0].remaining_ms, int64_t(4500));
    state.advance(9500, true);  // resume: hidden interval not charged
    CHECK_EQ(state.entries()[0].remaining_ms, int64_t(4500));
    state.advance(14000, true);  // 4500 elapsed -> expired
    CHECK(state.empty());

    // Max two entries; oldest is evicted on a third push.
    CHECK(state.push("a", "A", 20000, 1000));
    CHECK(state.push("b", "B", 20000, 1000));
    CHECK(state.push("c", "C", 20000, 1000));
    CHECK_EQ(state.size(), 2);
    CHECK_EQ(state.entries()[0].key, std::string("b"));
    CHECK_EQ(state.entries()[1].key, std::string("c"));
    CHECK(!state.push("b", "B2", 20000, 500));  // refresh keeps order, single entry
    CHECK_EQ(state.entries()[0].text, std::string("B2"));
    CHECK_EQ(state.entries()[0].remaining_ms, int64_t(500));
    CHECK(state.dismiss("b"));
    CHECK_EQ(state.size(), 1);
    CHECK_EQ(state.entries()[0].key, std::string("c"));
    state.clear();
    CHECK(state.empty());
}

static void test_homebrew_manifest_fixtures() {
    using namespace update;
    const char *valid = R"({
      "packages": [
        {"id": "io.github.batjeciftci.openxcloud.preview",
         "manifest": {"id": "io.github.batjeciftci.openxcloud.preview", "version": "9.9.9"}},
        {"id": "com.example.other", "manifest": {"version": "8.8.8"}},
        {"id": "io.github.batjeciftci.openxcloud",
         "manifest": {"id": "io.github.batjeciftci.openxcloud", "version": "0.2.10",
                      "releaseNotes": "- Faster startup\n- Audio fix"}}
      ]
    })";
    auto parsed = parse_homebrew_apps_json(valid);
    CHECK(parsed.ok());
    CHECK_EQ(parsed->version, std::string("0.2.10"));
    CHECK_EQ(parsed->release_notes, std::string("- Faster startup\n- Audio fix"));
    auto parsed_preview = parse_homebrew_apps_json(valid, ports::UpdateChannel::Preview);
    CHECK(parsed_preview.ok());
    CHECK_EQ(parsed_preview->version, std::string("9.9.9"));
    CHECK(parsed_preview->release_notes.empty());

    // Optional releaseNotes of non-string type is ignored for backwards compatibility.
    const char *non_string_notes = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud",
                    "manifest": {"version": "0.2.11", "releaseNotes": ["a", "b"]}}]
    })";
    auto parsed_bad_notes = parse_homebrew_apps_json(non_string_notes);
    CHECK(parsed_bad_notes.ok());
    CHECK_EQ(parsed_bad_notes->version, std::string("0.2.11"));
    CHECK(parsed_bad_notes->release_notes.empty());

    const char *preview_only = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud.preview",
                    "manifest": {"version": "0.2.2"}}]
    })";
    auto preview = parse_homebrew_apps_json(preview_only);
    CHECK(!preview.ok());
    CHECK_EQ(preview.error().code, std::string("update.not_found"));
    auto preview_selected = parse_homebrew_apps_json(preview_only, ports::UpdateChannel::Preview);
    CHECK(preview_selected.ok());
    CHECK_EQ(preview_selected->version, std::string("0.2.2"));

    const char *release_only = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud",
                    "manifest": {"version": "0.2.10"}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(release_only, ports::UpdateChannel::Preview).error().code,
             std::string("update.not_found"));

    const char *malformed = "{not json";
    auto bad_json = parse_homebrew_apps_json(malformed);
    CHECK(!bad_json.ok());
    CHECK_EQ(bad_json.error().code, std::string("update.parse"));

    const char *missing_packages = "{\"packages\":{}}";
    CHECK_EQ(parse_homebrew_apps_json(missing_packages).error().code, std::string("update.parse"));

    const char *non_string_id = R"({
      "packages": [{"id": 42, "manifest": {"version": "0.2.2"}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(non_string_id).error().code, std::string("update.parse"));

    const char *object_id = R"({
      "packages": [{"id": {"name": "release"}, "manifest": {"version": "0.2.2"}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(object_id).error().code, std::string("update.parse"));

    const char *null_id = R"({
      "packages": [{"id": null, "manifest": {"version": "0.2.2"}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(null_id).error().code, std::string("update.parse"));

    const char *missing_id = R"({
      "packages": [{"manifest": {"version": "0.2.2"}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(missing_id).error().code, std::string("update.parse"));

    const char *non_object_package = R"({
      "packages": [null]
    })";
    CHECK_EQ(parse_homebrew_apps_json(non_object_package).error().code, std::string("update.parse"));

    const char *non_object_manifest = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud", "manifest": "0.2.2"}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(non_object_manifest).error().code, std::string("update.parse"));

    const char *missing_version = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud", "manifest": {}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(missing_version).error().code, std::string("update.parse"));

    const char *numeric_version = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud", "manifest": {"version": 2}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(numeric_version).error().code, std::string("update.parse"));

    const char *empty_version = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud", "manifest": {"version": ""}}]
    })";
    CHECK_EQ(parse_homebrew_apps_json(empty_version).error().code, std::string("update.parse"));

    // The preview package is skipped before manifest validation; a valid release package still wins.
    const char *preview_malformed_ignored = R"({
      "packages": [
        {"id": "io.github.batjeciftci.openxcloud.preview", "manifest": "not-an-object"},
        {"id": "io.github.batjeciftci.openxcloud", "manifest": {"version": "0.2.10"}}
      ]
    })";
    auto ignored_preview = parse_homebrew_apps_json(preview_malformed_ignored);
    CHECK(ignored_preview.ok());
    if (ignored_preview.ok()) CHECK_EQ(ignored_preview->version, std::string("0.2.10"));

    const char *preview_malformed_only = R"({
      "packages": [
        {"id": "io.github.batjeciftci.openxcloud.preview", "manifest": {"version": 9}}
      ]
    })";
    CHECK_EQ(parse_homebrew_apps_json(preview_malformed_only).error().code,
             std::string("update.not_found"));
    CHECK_EQ(parse_homebrew_apps_json(preview_malformed_only, ports::UpdateChannel::Preview).error().code,
             std::string("update.parse"));

    const char *release_malformed_ignored = R"({
      "packages": [
        {"id": "io.github.batjeciftci.openxcloud", "manifest": "not-an-object"},
        {"id": "io.github.batjeciftci.openxcloud.preview", "manifest": {"version": "0.4.3"}}
      ]
    })";
    auto ignored_release =
        parse_homebrew_apps_json(release_malformed_ignored, ports::UpdateChannel::Preview);
    CHECK(ignored_release.ok());
    if (ignored_release.ok()) CHECK_EQ(ignored_release->version, std::string("0.4.3"));

    // Prerelease channel versions are parsed raw and rejected by the pure update decision.
    const char *prerelease = R"({
      "packages": [{"id": "io.github.batjeciftci.openxcloud", "manifest": {"version": "0.3.0-rc.1"}}]
    })";
    auto pre = parse_homebrew_apps_json(prerelease);
    CHECK(pre.ok());
    auto decision = application::evaluate_update("0.2.1", pre->version);
    CHECK(decision.status == application::UpdateCheckStatus::Invalid);
}

static void test_settings_backward_compat() {
    SettingsState state;
    state.prefer_ipv6 = 1;
    state.logs = 1;
    state.local_coop = 1;
    const std::string saved = storage::save_settings_text(state);
    CHECK(saved.find("auto_update_check") == std::string::npos);

    SettingsState loaded;
    storage::load_settings_text(saved, loaded);
    CHECK_EQ(loaded.prefer_ipv6, 1);
    CHECK_EQ(loaded.logs, 1);
    CHECK_EQ(loaded.local_coop, 1);

    // Legacy settings JSON containing the removed auto_update_check key still loads every
    // remaining value; the obsolete key is ignored whether it was saved true or false.
    const char *legacy = R"({
      "max_kbps": 15000,
      "audio_buffer_ms": 60,
      "resolution": "1080p",
      "fps": "60",
      "locale": "de-DE",
      "hud": true,
      "controller_layout": 2,
      "controller_deadzone": 3,
      "logs": true,
      "video_codec": "compat",
      "prefer_ipv6": true,
      "local_coop": true,
      "auto_update_check": false,
      "cloud_region": "weu"
    })";
    SettingsState old;
    storage::load_settings_text(legacy, old);
    CHECK_EQ(old.bitrate, 4);
    CHECK_EQ(SettingsState::kBitrates[old.bitrate], 15000u);
    CHECK_EQ(old.audio, 2);
    CHECK_EQ(old.resolution, 2);
    CHECK_EQ(old.fps_mode, 1);
    CHECK_EQ(old.locale, 3);
    CHECK_EQ(old.hud, 1);
    CHECK_EQ(old.layout, 2);
    CHECK_EQ(old.deadzone, 3);
    CHECK_EQ(old.logs, 1);
    CHECK_EQ(old.codec_profile, 1);
    CHECK_EQ(old.prefer_ipv6, 1);
    CHECK_EQ(old.local_coop, 1);
    CHECK_EQ(old.region, std::string("weu"));
    CHECK_EQ(old.region_bypass, std::string("off"));

    SettingsState low_bitrate;
    storage::load_settings_text(R"({"max_kbps": 1000})", low_bitrate);
    CHECK_EQ(low_bitrate.bitrate, 10);
    CHECK_EQ(SettingsState::kBitrates[low_bitrate.bitrate], 1000u);
    CHECK_EQ(low_bitrate.local_coop, 0);  // absent setting keeps Local co-op off
    CHECK_EQ(low_bitrate.deadzone, 0);    // absent setting keeps deadzone Off
    CHECK_EQ(low_bitrate.rumble, 1);      // absent setting keeps Controller rumble On

    SettingsState defaults;
    defaults.defaults();
    CHECK_EQ(defaults.prefer_ipv6, 0);
    CHECK_EQ(defaults.logs, 0);
    CHECK_EQ(defaults.local_coop, 0);
    CHECK_EQ(defaults.deadzone, 0);
    CHECK_EQ(defaults.rumble, 1);
    CHECK_EQ(std::string(SettingsState::kDeadzones[defaults.deadzone]), std::string("Off"));
    CHECK(storage::save_settings_text(defaults).find("\"controller_rumble\": true") != std::string::npos);
    CHECK(storage::save_settings_text(defaults).find("auto_update_check") == std::string::npos);

    SettingsState rumble_off;
    rumble_off.rumble = 0;
    const std::string rumble_json = storage::save_settings_text(rumble_off);
    CHECK(rumble_json.find("\"controller_rumble\": false") != std::string::npos);
    SettingsState rumble_loaded;
    storage::load_settings_text(rumble_json, rumble_loaded);
    CHECK_EQ(rumble_loaded.rumble, 0);

    SettingsState high;
    high.resolution = 4;
    high.local_coop = 1;
    const std::string high_saved = storage::save_settings_text(high);
    CHECK(high_saved.find("\"resolution\": \"1440p\"") != std::string::npos);
    CHECK(high_saved.find("\"local_coop\": true") != std::string::npos);
    SettingsState high_loaded;
    storage::load_settings_text(high_saved, high_loaded);
    CHECK_EQ(high_loaded.resolution, 4);
    CHECK_EQ(high_loaded.local_coop, 1);

    // UI animations round-trip (Auto / Smooth / Reduced) and Auto capability resolution.
    CHECK(defaults.resolve_motion_fluid(true));
    CHECK(!defaults.resolve_motion_fluid(false));
    SettingsState anim;
    anim.ui_animations = 1;
    CHECK(anim.resolve_motion_fluid(false));
    const std::string smooth_json = storage::save_settings_text(anim);
    CHECK(smooth_json.find("\"ui_animations\": \"smooth\"") != std::string::npos);
    SettingsState anim_loaded;
    storage::load_settings_text(smooth_json, anim_loaded);
    CHECK_EQ(anim_loaded.ui_animations, 1);
    anim.ui_animations = 2;
    CHECK(!anim.resolve_motion_fluid(true));
    storage::load_settings_text(storage::save_settings_text(anim), anim_loaded);
    CHECK_EQ(anim_loaded.ui_animations, 2);

    // Startup sound default (1) and round-trip persistence (0 / 1).
    CHECK_EQ(defaults.startup_sound, 1);
    SettingsState sound_missing;
    sound_missing.startup_sound = 0;
    storage::load_settings_text("{}", sound_missing);
    CHECK_EQ(sound_missing.startup_sound, 1);
    SettingsState sound_off;
    sound_off.startup_sound = 0;
    const std::string sound_json = storage::save_settings_text(sound_off);
    CHECK(sound_json.find("\"startup_sound\": false") != std::string::npos);
    SettingsState sound_loaded;
    storage::load_settings_text(sound_json, sound_loaded);
    CHECK_EQ(sound_loaded.startup_sound, 0);
    sound_off.startup_sound = 1;
    storage::load_settings_text(storage::save_settings_text(sound_off), sound_loaded);
    CHECK_EQ(sound_loaded.startup_sound, 1);

    // Accessibility settings defaults, clamping and round-trip persistence (Normal=0, Large=1, Extra large=2).
    SettingsState acc_defaults;
    CHECK_EQ(acc_defaults.high_contrast, 0);
    CHECK_EQ(acc_defaults.text_scale, 0);
    CHECK_EQ(SettingsState::kTextScaleCount, 3);
    for (int scale = 0; scale < SettingsState::kTextScaleCount; ++scale) {
        SettingsState s;
        s.high_contrast = scale == 1 ? 1 : 0;
        s.text_scale = scale;
        SettingsState loaded;
        storage::load_settings_text(storage::save_settings_text(s), loaded);
        CHECK_EQ(loaded.high_contrast, s.high_contrast);
        CHECK_EQ(loaded.text_scale, scale);
    }
    SettingsState acc_loaded;
    storage::load_settings_text(R"({"high_contrast":9,"text_scale":-3})", acc_loaded);
    CHECK_EQ(acc_loaded.high_contrast, 1);
    CHECK_EQ(acc_loaded.text_scale, 0);
    storage::load_settings_text(R"({"text_scale":99})", acc_loaded);
    CHECK_EQ(acc_loaded.text_scale, 2);
    storage::load_settings_text(R"({"high_contrast":true,"text_scale":true})", acc_loaded);
    CHECK_EQ(acc_loaded.high_contrast, 1);
    CHECK_EQ(acc_loaded.text_scale, 1);
    storage::load_settings_text(R"({"text_scale":"extra_large"})", acc_loaded);
    CHECK_EQ(acc_loaded.text_scale, 2);

    // Performance overlay (hud) 3-mode round-trip + legacy bool/int/string compatibility.
    for (int mode = 0; mode < SettingsState::kHudModeCount; mode++) {
        SettingsState s;
        s.hud = mode;
        const std::string text = storage::save_settings_text(s);
        SettingsState back;
        storage::load_settings_text(text, back);
        CHECK_EQ(back.hud, mode);
    }
    {
        SettingsState back;
        storage::load_settings_text(R"({"hud": true})", back);
        CHECK_EQ(back.hud, 1);
        storage::load_settings_text(R"({"hud": false})", back);
        CHECK_EQ(back.hud, 0);
        storage::load_settings_text(R"({"hud": 2})", back);
        CHECK_EQ(back.hud, 2);
        storage::load_settings_text(R"({"hud": 99})", back);
        CHECK_EQ(back.hud, 2);
        storage::load_settings_text(R"({"hud": 5000000000})", back);
        CHECK_EQ(back.hud, 2);
        storage::load_settings_text(R"({"hud": -5000000000})", back);
        CHECK_EQ(back.hud, 0);
        storage::load_settings_text(R"({"hud": "detailed"})", back);
        CHECK_EQ(back.hud, 2);
        storage::load_settings_text(R"({"hud": "compact"})", back);
        CHECK_EQ(back.hud, 1);
        storage::load_settings_text(R"({"hud": "off"})", back);
        CHECK_EQ(back.hud, 0);
    }

    // Region-lock bypass defaults to off, round-trips codes, and rejects missing or invalid values.
    CHECK_EQ(defaults.region_bypass, std::string("off"));
    CHECK(storage::save_settings_text(defaults).find("\"region_bypass\": \"off\"") != std::string::npos);
    const char *bypass_codes[] = {"off", "br", "jp", "kr", "pl", "us"};
    for (const char *code : bypass_codes) {
        SettingsState bypass_set;
        bypass_set.region_bypass = code;
        const std::string bypass_json = storage::save_settings_text(bypass_set);
        CHECK(bypass_json.find(std::string("\"region_bypass\": \"") + code + "\"") != std::string::npos);
        SettingsState bypass_loaded;
        storage::load_settings_text(bypass_json, bypass_loaded);
        CHECK_EQ(bypass_loaded.region_bypass, std::string(code));
    }
    SettingsState bypass_missing;
    bypass_missing.region_bypass = "us";
    storage::load_settings_text("{}", bypass_missing);
    CHECK_EQ(bypass_missing.region_bypass, std::string("off"));
    SettingsState bypass_invalid;
    bypass_invalid.region_bypass = "us";
    storage::load_settings_text(R"({"region_bypass":"de"})", bypass_invalid);
    CHECK_EQ(bypass_invalid.region_bypass, std::string("off"));
    storage::load_settings_text(R"({"region_bypass":7})", bypass_invalid);
    CHECK_EQ(bypass_invalid.region_bypass, std::string("off"));
    SettingsState bypass_reset;
    bypass_reset.region_bypass = "kr";
    bypass_reset.defaults();
    CHECK_EQ(bypass_reset.region_bypass, std::string("off"));
    SettingsState bypass_bad_save;
    bypass_bad_save.region_bypass = "zz";
    CHECK(storage::save_settings_text(bypass_bad_save).find("\"region_bypass\": \"off\"") != std::string::npos);

    // Adaptive bitrate defaults to Balanced (0), round-trips all 3 modes, and stays backwards-compatible.
    CHECK_EQ(defaults.adaptive_bitrate, 0);
    CHECK_EQ(SettingsState::kAdaptiveBitrateCount, 3);
    CHECK(storage::save_settings_text(defaults).find("\"adaptive_bitrate\": \"balanced\"") != std::string::npos);
    CHECK_EQ(old.adaptive_bitrate, 0);  // legacy JSON without key defaults to Balanced (0)
    for (int mode = 0; mode < SettingsState::kAdaptiveBitrateCount; ++mode) {
        SettingsState abr;
        abr.adaptive_bitrate = mode;
        const std::string abr_json = storage::save_settings_text(abr);
        SettingsState abr_back;
        storage::load_settings_text(abr_json, abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, mode);
    }
    {
        SettingsState abr_back;
        abr_back.adaptive_bitrate = 2;
        storage::load_settings_text("{}", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 0);
        storage::load_settings_text(R"({"adaptive_bitrate": 1})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 1);
        storage::load_settings_text(R"({"adaptive_bitrate": 2})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 2);
        storage::load_settings_text(R"({"adaptive_bitrate": 99})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 2);
        storage::load_settings_text(R"({"adaptive_bitrate": -7})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 0);
        storage::load_settings_text(R"({"adaptive_bitrate": "performance"})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 1);
        storage::load_settings_text(R"({"adaptive_bitrate": "quality"})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 2);
        storage::load_settings_text(R"({"adaptive_bitrate": "balanced"})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 0);
        storage::load_settings_text(R"({"adaptive_bitrate": null})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 0);
        storage::load_settings_text(R"({"adaptive_bitrate": "invalid"})", abr_back);
        CHECK_EQ(abr_back.adaptive_bitrate, 0);
        abr_back.adaptive_bitrate = 1;
        abr_back.defaults();
        CHECK_EQ(abr_back.adaptive_bitrate, 0);
    }
}

static void test_update_translations() {
    const char *keys[] = {
        "Check for updates",
        "Checks the latest Homebrew release. OpenXCloud only notifies you and never downloads or installs updates.",
        "Checking for updates",
        "Checking the latest published release.",
        "Up to date",
        "Update available",
        "What's new",
        "Couldn’t check for updates",
        "Couldn’t open the browser",
        "You have the latest version, {version}.",
        "Version {version} is available. Open the release page to update through Homebrew Channel.",
        "Check your internet connection and try again.",
        "The update server returned an unexpected response. Try again later.",
        "Update through Homebrew Channel on your TV instead.",
        "Open release page",
        "Update {version} available",
        "Update checks are unavailable during a game session.",
        "A controller is required to play",
        "Already connected? Press any button on your controller.",
        "Connect controller",
        "Continue anyway",
        "Controller disconnected",
        "Reconnect your controller to resume playing",
        "Finding a cloud console",
        "Waiting in queue\xE2\x80\xA6",
        "Waiting for a cloud server",
        "Waking console",
        "Connecting stream",
        "Provisioning your cloud session",
        "Negotiating the session",
        "Step {n} of {m}",
        "{n} unlocked",
        "Controller rumble",
        "Startup sound",
        "Plays a short startup sound during the opening animation.",
        "Pair a new controller",
        "No controllers connected",
        "Select your controller and press OK / A to pair.",
        "Quick play",
        "Press any button to test",
        "Not available on Xbox Cloud Gaming",
        "Friends",
        "No recent achievements yet",
        "No friends online right now",
        "Xbox Live social info unavailable",
        "Loading achievements\xE2\x80\xA6",
        "Loading friends\xE2\x80\xA6",
        "Just now",
        "{n}m ago",
        "{n}h ago",
        "{n}d ago",
        "{n}w ago",
        "{n}m played",
        "{h}h played",
        "{h}h {m}m played",
        "< 1m left",
        "{n}m left",
        "{h}h left",
        "{h}h {m}m left",
        "Today",
        "Past week",
        "Past month",
        "Older",
        "Open Homebrew Channel",
        "Open releases",
        "Scan the QR code or install the new .wgt from your PC.",
        "Scan the QR code or open Homebrew Channel to update.",
        "Version {version} is available. Scan the QR code or open Homebrew Channel to update.",
        "Version {version} is available. Scan the QR code or open the release page to update.",
        "Owned (BYOG)",
        "Popular & recently played",
        "Refresh",
        "Set up Remote Play",
        "On your Xbox, open Settings > Devices & connections > Remote features.",
        "Turn on Enable remote features and set Power options to Sleep.",
        "Press Refresh below to find your console.",
        "High contrast",
        "Increases border, muted text and focus ring contrast.",
        "Text size",
        "Large",
        "Increases UI text size for easier reading from the couch.",
        "Bypass region lock",
        "Spoofs the Xbox Cloud Gaming login location with a supported country's IP address. Use at your own risk, like a VPN. Applies after refresh or next launch.",
        "Brazil",
        "Japan",
        "Korea",
        "Poland",
        "United States",
        "Adaptive bitrate",
        "Balanced (Auto)",
        "Performance",
        "Quality (Fixed)",
        "Balanced (Auto) lowers bitrate during Wi-Fi bursts and recovers when stable. Performance reacts faster for lower latency. Quality (Fixed) keeps the configured maximum.",
    };
    static const char *const codes[] = {"en-US", "nl-NL", "tr-TR", "fr-FR", "de-DE",
                                        "es-ES", "it-IT", "pt-PT", "pl-PL", "ru-RU"};
    for (const char *code : codes) {
        i18n::set_language(code);
        for (const char *key : keys) {
            const char *tr = i18n::tr(key);
            CHECK(tr != nullptr && *tr);
            if (std::strcmp(code, "en-US") != 0) CHECK(std::strcmp(tr, key) != 0);
        }
    }
    i18n::set_language("en-US");
    CHECK_EQ(i18n::tr_format("Update {version} available", "0.2.10"), std::string("Update 0.2.10 available"));
    i18n::set_language("de-DE");
    CHECK_EQ(i18n::tr_format("Update {version} available", "0.2.10"), std::string("Update 0.2.10 verfügbar"));
    CHECK(i18n::tr("Try again") != nullptr);
    i18n::set_language("en-US");
}

int main() {
    test_version_parsing_and_compare();
    test_update_decisions_and_port_mapping();
    test_auto_check_gate();
    test_compact_release_notes();
    test_manual_update_gate();
    test_toast_queue();
    test_homebrew_manifest_fixtures();
    test_settings_backward_compat();
    test_update_translations();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
