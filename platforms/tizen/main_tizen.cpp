// Tizen TV composition root: owns ports/adapters, runs App::tick from the browser main loop
// and keeps persistent storage on IndexedDB at /conf.
#include "tv_app.hpp"

#if defined(__EMSCRIPTEN__)

#include <SDL2/SDL.h>
#include <emscripten.h>
#include <rtc/global.hpp>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "posix/clock.hpp"
#include "posix/log.hpp"
#include "update_client.hpp"
#include "artwork_client.hpp"
#include "auth.hpp"
#include "catalog.hpp"
#include "http.hpp"
#include "social_client.hpp"
#include "xbox_protocol.hpp"
#include "account_roster_store.hpp"
#include "file_storage.hpp"
#include "scoped_storage.hpp"
#include "audio_decoder.hpp"
#include "stream_session_adapter.hpp"
#include "screens.hpp"
#include "ui.hpp"
#include "tv_app_support.hpp"
#include "application/boot_chime.hpp"
#include "application/catalog_use_case.hpp"
#include "application/session_use_case.hpp"
#include "application/sign_in_use_case.hpp"
#include "adapters/emss_media_sink.hpp"
#include "adapters/tizen_gamepad_port.hpp"
#include "adapters/tizen_http_policy.hpp"
#include "adapters/tizen_platform_port.hpp"
#include "adapters/tizen_window.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

namespace xs::tizen {
void set_http_debug_proxy_allowed(bool allowed);
bool native_sockets_available_here();
bool tizen_tv_fetch_fallback_supported();
}  // namespace xs::tizen

using namespace xs;
using namespace xs::tizen;
using namespace xs::tv::app_detail;

namespace {

constexpr const char *kConfDir = "/conf";
constexpr const char *kCaBundlePath = "/etc/ssl/certs/ca-certificates.crt";

struct Runtime {
    std::unique_ptr<storage::FileStorage> storage;
    std::unique_ptr<storage::ScopedStoragePort> account_storage;
    std::unique_ptr<Auth> auth;
    std::unique_ptr<XboxAuthClient> auth_client;
    std::unique_ptr<CurlHttpClient> http_client;
    std::unique_ptr<XboxCatalogClient> catalog_client;
    std::unique_ptr<XboxSocialClient> social_client;
    std::unique_ptr<application::CatalogUseCase> catalog_use_case;
    std::unique_ptr<application::SignInUseCase> sign_in_use_case;
    std::unique_ptr<AudioDecoder> decoder;
    std::unique_ptr<EmssMediaSink> sink;
    std::unique_ptr<XboxArtworkClient> artwork_client;
    std::unique_ptr<StreamSessionAdapter> stream_adapter;
    std::unique_ptr<application::SessionUseCase> session_use_case;
    std::unique_ptr<update::HomebrewUpdateClient> update_client;
    PosixClock clock;
    std::unique_ptr<TizenPlatformPort> platform;
    std::unique_ptr<TizenWindow> window;
    std::unique_ptr<ui::Ui> ui;
    SDL_Texture *logo = nullptr;
    std::unique_ptr<TizenGamepadPort> gamepads;
    std::unique_ptr<App> app;
    bool boot_chime_prepared = false;
    int boot_chime_wait_frames = 0;
    std::string ca_bundle;
    bool diag_enabled = false;
    bool ready = false;
    bool init_failed = false;
    bool boot_splash_hidden = false;
    double started_seconds = 0.0;
    double last_worker_prewarm_s = 0.0;
    int worker_prewarm_count = 0;
    uint64_t synced_conf_gen = 0;
    double last_conf_sync_s = 0.0;
};

Runtime *g_runtime = nullptr;

std::string json_escape(const std::string &text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

template <typename T>
void add_json_num(std::ostringstream &out, const char *key, T value, bool &first) {
    if (!first) out << ',';
    first = false;
    out << '"' << key << "\":" << value;
}

void add_json_bool(std::ostringstream &out, const char *key, bool value, bool &first) {
    add_json_num(out, key, value ? "true" : "false", first);
}

void add_json_str(std::ostringstream &out, const char *key, const std::string &value, bool &first) {
    if (!first) out << ',';
    first = false;
    out << '"' << key << "\":\"" << json_escape(value) << '"';
}

std::string build_diag_json(App &app, TizenPlatformPort &platform) {
    const ports::DiagnosticState st = app.build_diagnostics_state();
    std::ostringstream out;
    out << '{';
    bool first = true;
    add_json_str(out, "screen", st.screen, first);
    add_json_str(out, "modal", st.modal, first);
    add_json_bool(out, "idle", st.idle, first);
    add_json_bool(out, "busy", st.busy, first);
    add_json_bool(out, "loading", st.loading, first);
    add_json_bool(out, "has_error", st.has_error, first);
    add_json_bool(out, "signin_waiting", st.signin_waiting, first);
    add_json_bool(out, "signin_code_ready", st.signin_code_ready, first);
    add_json_bool(out, "modern_tv", st.modern_tv, first);
    add_json_bool(out, "cloudgame_capable", st.cloudgame_capable, first);
    add_json_num(out, "search_results", st.search_results, first);
    add_json_str(out, "tizen_release", platform.release(), first);

    if (!first) out << ',';
    first = false;
    out << "\"focus\":{\"path\":\"" << json_escape(st.focus.path) << "\",\"kind\":\""
        << json_escape(st.focus.kind) << "\",\"id\":\"" << json_escape(st.focus.id) << "\",\"label\":\""
        << json_escape(st.focus.label) << "\"}";

    out << ",\"actions\":[";
    for (size_t i = 0; i < st.actions.size(); i++) {
        const auto &a = st.actions[i];
        if (i) out << ',';
        out << "{\"id\":\"" << json_escape(a.id) << "\",\"label\":\"" << json_escape(a.label)
            << "\",\"kind\":\"" << json_escape(a.kind) << "\",\"selected\":"
            << (a.selected ? "true" : "false") << ",\"focused\":" << (a.focused ? "true" : "false") << '}';
    }
    out << ']';

    out << ",\"stream\":{";
    bool sf = true;
    add_json_bool(out, "active", st.stream.active, sf);
    add_json_bool(out, "streaming_screen", st.stream.streaming_screen, sf);
    add_json_bool(out, "menu_open", st.stream.menu_open, sf);
    add_json_bool(out, "pip", st.stream.pip, sf);
    add_json_bool(out, "background", st.stream.background, sf);
    add_json_num(out, "width", st.stream.width, sf);
    add_json_num(out, "height", st.stream.height, sf);
    add_json_num(out, "video_frames", st.stream.video_frames, sf);
    add_json_num(out, "audio_packets", st.stream.audio_packets, sf);
    add_json_num(out, "decode_errors", st.stream.decode_errors, sf);
    add_json_num(out, "audio_feed_errors", st.stream.audio_feed_errors, sf);
    add_json_num(out, "rtp_packets", st.stream.rtp_packets, sf);
    add_json_num(out, "rtp_lost", st.stream.rtp_lost, sf);
    add_json_str(out, "codec", st.stream.codec, sf);
    out << '}';

    out << ",\"input\":{";
    bool inf = true;
    add_json_bool(out, "physical_gamepad", st.input.physical_gamepad, inf);
    add_json_str(out, "pad_name", st.input.pad_name, inf);
    add_json_str(out, "transport", st.input.transport, inf);
    add_json_str(out, "aggregation", st.input.aggregation, inf);
    add_json_num(out, "physical_pads", st.input.physical_pads, inf);
    out << '}';

    out << ",\"settings\":{";
    bool setf = true;
    add_json_num(out, "resolution", st.settings.resolution, setf);
    add_json_num(out, "fps_mode", st.settings.fps_mode, setf);
    add_json_num(out, "bitrate", st.settings.bitrate, setf);
    add_json_num(out, "audio", st.settings.audio, setf);
    add_json_num(out, "layout", st.settings.layout, setf);
    add_json_num(out, "deadzone", st.settings.deadzone, setf);
    add_json_num(out, "codec_profile", st.settings.codec_profile, setf);
    add_json_bool(out, "local_coop", st.input.local_coop, setf);
    add_json_str(out, "region_bypass", st.settings.region_bypass, setf);
    out << '}';

    out << ",\"update\":{";
    bool uf = true;
    add_json_str(out, "dialog", st.update.dialog, uf);
    add_json_str(out, "current_version", st.update.current_version, uf);
    add_json_str(out, "latest_version", st.update.latest_version, uf);
    add_json_bool(out, "toast_visible", st.update.toast_visible, uf);
    out << '}';
    out << '}';
    return out.str();
}

void install_js_hooks() {
    EM_ASM((function() {
        if (window.__xcDiag) return;
        var waiters = [];
        window.xcAfterFrame = function() {
            if (!waiters.length) return;
            var canvas = document.getElementById("canvas");
            var url = "";
            try {
                if (canvas && canvas.toDataURL) url = canvas.toDataURL("image/png");
            } catch (e) {
                url = "";
            }
            var pending = waiters;
            waiters = [];
            for (var i = 0; i < pending.length; i++) {
                try { pending[i](url); } catch (e) {}
            }
        };
        window.__xcDiag = {
            enabled: true,
            key: function(keyCode, down) {
                if (window.Module && typeof Module._xc_tizen_key_event === "function") {
                    Module._xc_tizen_key_event(keyCode | 0, down ? 1 : 0);
                }
            },
            gamepad: function(index, present, buttons, lx, ly, rx, ry, lt, rt, playstation) {
                if (window.Module && typeof Module._xc_tizen_debug_gamepad === "function") {
                    Module._xc_tizen_debug_gamepad(index | 0, present ? 1 : 0, (buttons || 0) | 0,
                        lx | 0, ly | 0, rx | 0, ry | 0, lt | 0, rt | 0, playstation ? 1 : 0);
                }
            },
            state: function() {
                if (window.Module && typeof Module._xc_tizen_debug_state === "function") {
                    Module._xc_tizen_debug_state();
                    try { return JSON.parse(window.__xcDiagState || "{}"); } catch (e) { return {}; }
                }
                return {};
            },
            nativeSockets: function() {
                if (window.Module && typeof Module._xc_tizen_debug_native_sockets === "function") {
                    return Module._xc_tizen_debug_native_sockets() !== 0;
                }
                return false;
            },
            screenshot: function() {
                return new Promise(function(resolve) {
                    waiters.push(resolve);
                    setTimeout(function() {
                        if (waiters.indexOf(resolve) >= 0) window.xcAfterFrame();
                    }, 250);
                });
            }
        };
    })());
}

void initialize_samsung_tv_identity() {
    const bool active = EM_ASM_INT({
        return (typeof window !== "undefined" &&
                typeof window.xcIsRealTizenTvRuntime === "function" &&
                window.xcIsRealTizenTvRuntime() === true) ? 1 : 0;
    }) != 0;
    if (!active) {
        LOGI("main", "Samsung TV cloud identity inactive");
        return;
    }
    char duid[256] = {0};
    char os_ver[32] = {0};
    EM_ASM({
        var duid = "";
        if (typeof window.xcGetSamsungTvDuid === "function") duid = window.xcGetSamsungTvDuid();
        stringToUTF8(String(duid || ""), $0, $1);
        var ver = "";
        if (typeof window.xcGetTizenVersion === "function") ver = window.xcGetTizenVersion();
        stringToUTF8(String(ver || ""), $2, $3);
    }, duid, static_cast<int>(sizeof duid), os_ver, static_cast<int>(sizeof os_ver));
    const std::string duid_value = duid[0] ? std::string(duid) : std::string();
    const std::string os_version = os_ver[0] ? std::string(os_ver) : std::string();
    tizen::configure_samsung_tv_identity(true, duid_value, os_version);
    LOGI("main", "Samsung TV cloud identity active (%s, Tizen %s)",
         duid_value.empty() ? "DUID unavailable" : "DUID available",
         samsung_tv_identity().os_version.c_str());
}

bool debug_mode_requested() {
    const bool from_js = EM_ASM_INT({
        return window.__xcDebugRequested ? 1 : 0;
    }) != 0;
    if (from_js) return true;
    return access("/conf/debug", F_OK) == 0;
}

int seed_debug_conf_from_js() {
    return EM_ASM_INT({
        if (window.__xcDebugRequested !== true) return 0;
        var entries = window.__xcSeedFiles;
        if (!Array.isArray(entries)) return 0;
        // Exact allowlist matching e2e_tizen.py SEED_ALLOWED_FILES with per-file and total caps.
        var allowed = Object.create(null);
        allowed["tokens.json"] = 65536;
        allowed["settings.json"] = 65536;
        allowed["cache/startup.json"] = 2 * 1024 * 1024;
        allowed["cache/startup-avatar.bin"] = 512 * 1024;
        var maxTotalBytes = 3 * 1024 * 1024;
        var totalBytes = 0;
        var seen = Object.create(null);
        var written = 0;
        try {
            if (entries.length > 4) return -1;
            for (var i = 0; i < entries.length; i++) {
                var item = entries[i];
                if (!item || typeof item.path !== "string" || typeof item.b64 !== "string") continue;
                var rel = item.path;
                if (!Object.prototype.hasOwnProperty.call(allowed, rel) || seen[rel]) continue;
                seen[rel] = true;
                var maxFileBytes = allowed[rel];
                var bin = atob(item.b64);
                if (bin.length > maxFileBytes || totalBytes + bin.length > maxTotalBytes) {
                    return -1;
                }
                var bytes = new Uint8Array(bin.length);
                for (var k = 0; k < bin.length; k++) {
                    bytes[k] = bin.charCodeAt(k) & 0xFF;
                }
                var cur = "/conf";
                if (rel.indexOf("cache/") === 0) {
                    cur = "/conf/cache";
                    if (FS.analyzePath(cur).exists) {
                        var dst = FS.lstat(cur);
                        if (FS.isLink(dst.mode) || !FS.isDir(dst.mode)) return -1;
                    } else {
                        FS.mkdir(cur, 448);
                    }
                }
                var target = "/conf/" + rel;
                if (FS.analyzePath(target).exists) {
                    var tst = FS.lstat(target);
                    if (FS.isLink(tst.mode) || !FS.isFile(tst.mode)) return -1;
                }
                FS.writeFile(target, bytes);
                try { FS.chmod(target, 384); } catch (chmodErr) {}
                totalBytes += bin.length;
                written++;
            }
        } catch (e) {
            return -1;
        } finally {
            try { delete window.__xcSeedFiles; } catch (delErr) { window.__xcSeedFiles = undefined; }
        }
        return written;
    });
}

void stop_tizen_boot_chime(Runtime *rt) {
    if (!rt) return;
    rt->boot_chime_prepared = false;
    rt->boot_chime_wait_frames = 0;
    EM_ASM({
        if (typeof window.__xcStopBootChime === "function") {
            window.__xcStopBootChime();
        }
    });
}

void destroy_runtime(Runtime *rt) {
    if (!rt) return;
    stop_tizen_boot_chime(rt);
    if (rt->app) {
        rt->app->shutdown();
        if (rt->app->has_detached_threads()) {
            // A fatal or page-unload teardown detached a live background thread that still
            // references App and its services; leave the runtime allocated until page exit.
            LOGW("main", "Skipping runtime destruction: background threads still running");
            rt->ready = false;
            return;
        }
        rt->app.reset();
    }
    if (rt->sink) {
        rt->sink->close();
        rt->sink.reset();
    }
    rt->gamepads.reset();
    rt->stream_adapter.reset();
    rt->session_use_case.reset();
    rt->catalog_use_case.reset();
    rt->sign_in_use_case.reset();
    rt->catalog_client.reset();
    rt->artwork_client.reset();
    rt->update_client.reset();
    rt->auth_client.reset();
    rt->auth.reset();
    rt->account_storage.reset();
    rt->http_client.reset();
    rt->storage.reset();
    rt->decoder.reset();
    screens::set_logo_mask(nullptr);
    screens::set_logo(nullptr);
    if (rt->logo && rt->ui) SDL_DestroyTexture(rt->logo);
    rt->logo = nullptr;
    rt->ui.reset();
    if (rt->window) rt->window->close();
    rt->window.reset();
    rt->platform.reset();
    SDL_Quit();
    rt->ready = false;
}

void initialize_runtime(Runtime *rt) {
    rt->diag_enabled = debug_mode_requested();
    ports::set_log_debug(rt->diag_enabled);

    bool proxy_allowed = false;
    if (rt->diag_enabled) {
        const int seeded = seed_debug_conf_from_js();
        if (seeded > 0) {
            LOGI("main", "Seeded %d debug conf file(s)", seeded);
        } else if (seeded < 0) {
            LOGW("main", "Debug conf seeding failed");
        }
        proxy_allowed = EM_ASM_INT({
            return (window.__xcDebugRequested === true &&
                    typeof window.__xcHttpProxy === "string" &&
                    window.__xcHttpProxy.length > 0) ? 1 : 0;
        }) != 0;
    }
    set_http_debug_proxy_allowed(proxy_allowed);

    http::global_init();
    // Bound libdatachannel's global worker pool; extra pthreads grow the pool dynamically.
    rtc::SetThreadPoolSize(2);
    initialize_samsung_tv_identity();
    if (access(kCaBundlePath, R_OK) == 0) {
        rt->ca_bundle = kCaBundlePath;
        http::set_ca_bundle(rt->ca_bundle);
    }
    // main_loop waits for the IDBFS /conf mount before initialize_runtime() runs.
    {
        const http::ClientCertLookup cert = http::load_client_cert_from_dir(kConfDir);
        if (cert.status == http::ClientCertStatus::Valid) {
            http::set_client_cert(cert.config);
            const SamsungTvIdentity identity = samsung_tv_identity();
            set_samsung_tv_identity(true, identity.active ? identity.duid : std::string(),
                                    identity.active ? identity.os_version : std::string());
            LOGI("main", "Samsung BYO mTLS client certificate configured");
        } else if (cert.status != http::ClientCertStatus::Absent) {
            LOGW("main", "Samsung BYO mTLS client certificate incomplete or invalid; BYO mTLS disabled");
        }
    }
    LOGI("main", "Tizen HTTP: CA bundle %s, debug fetch proxy %s, direct TV fetch fallback %s",
         rt->ca_bundle.empty() ? "missing" : "ready", proxy_allowed ? "enabled" : "disabled",
         tizen_tv_fetch_fallback_supported() ? "eligible" : "disabled");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        LOGE("main", "SDL_Init: %s", SDL_GetError());
        return;
    }
    rt->platform = std::make_unique<TizenPlatformPort>();
    rt->window = std::make_unique<TizenWindow>(rt->platform->capabilities().exclusive_gamepad_hint);
    const auto window_open = rt->window->open({1920, 1080, true});
    if (!window_open) {
        LOGE("main", "window open failed: %s", window_open.error().message_key.c_str());
        destroy_runtime(rt);
        return;
    }

    rt->storage = std::make_unique<storage::FileStorage>(kConfDir);
    storage::AccountRosterStore roster_store(*rt->storage);
    const AccountRoster initial_roster =
        roster_store.load_or_migrate(static_cast<int64_t>(rt->clock.unix_seconds()));
    std::string initial_account_id = initial_roster.active_id;
    if (!application::is_valid_account_id(initial_account_id))
        initial_account_id = storage::kLegacyDefaultAccountId;
    rt->account_storage =
        std::make_unique<storage::ScopedStoragePort>(*rt->storage, initial_account_id);
    rt->auth = std::make_unique<Auth>(*rt->account_storage, "tokens.json");
    rt->auth_client = std::make_unique<XboxAuthClient>(*rt->auth);
    rt->http_client = std::make_unique<CurlHttpClient>();
    rt->catalog_client = std::make_unique<XboxCatalogClient>(*rt->http_client, *rt->auth_client);
    rt->social_client = std::make_unique<XboxSocialClient>(
        *rt->http_client, *rt->auth_client,
        [auth = rt->auth_client.get()] { return auth->xbl_credential(); });
    rt->catalog_use_case = std::make_unique<application::CatalogUseCase>(*rt->catalog_client);
    rt->sign_in_use_case = std::make_unique<application::SignInUseCase>(*rt->auth_client);
    rt->decoder = std::make_unique<AudioDecoder>();
    rt->sink = std::make_unique<EmssMediaSink>(*rt->decoder, "xc-video", rt->platform->supports_1440p_emss());
    rt->artwork_client = std::make_unique<XboxArtworkClient>(*rt->http_client);
    rt->stream_adapter = std::make_unique<StreamSessionAdapter>(*rt->auth_client, *rt->sink);
    rt->session_use_case = std::make_unique<application::SessionUseCase>(*rt->stream_adapter, *rt->stream_adapter,
                                                                         *rt->stream_adapter);
    rt->update_client = std::make_unique<update::HomebrewUpdateClient>(rt->ca_bundle, update_channel());

    try {
        rt->ui = std::make_unique<ui::Ui>(rt->window->renderer(), std::vector<std::string>{"/fonts", "/usr/share/fonts"});
    } catch (const std::exception &e) {
        LOGE("main", "UI font load failed: %s", e.what());
        destroy_runtime(rt);
        return;
    }
    if (FILE *f = std::fopen("/logo.png", "rb")) {
        std::string bytes;
        char buf[16384];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
        std::fclose(f);
        if (!bytes.empty()) {
            rt->logo = rt->ui->load_image_white(bytes, false);
        }
    }
    screens::set_logo(rt->logo);
    screens::set_logo_mask(rt->logo);

    rt->gamepads = std::make_unique<TizenGamepadPort>();
    try {
        rt->app = std::make_unique<App>(
            *rt->platform, *rt->gamepads, *rt->auth_client, *rt->auth_client, *rt->sign_in_use_case,
            *rt->catalog_use_case, *rt->session_use_case, *rt->stream_adapter, *rt->storage,
            *rt->account_storage, rt->clock, *rt->window, *rt->http_client, *rt->artwork_client, *rt->sink,
            *rt->update_client, *rt->ui, nullptr, nullptr, rt->platform->release(),
            std::string(XC_APP_VERSION), rt->social_client.get(), /*companion=*/nullptr);
    } catch (const std::exception &e) {
        LOGE("main", "App init failed: %s", e.what());
        destroy_runtime(rt);
        return;
    }
    // Defer WASM PCM synthesis by one frame so Frame 0 paints and hides #xc-boot without
    // spawning a pthread that can deadlock the Emscripten main thread during join().
    rt->app->set_boot_chime_hooks(
        [rt] {
            if (rt->boot_chime_prepared) return;
            rt->boot_chime_prepared = true;
            rt->boot_chime_wait_frames = 1;
        },
        [rt] {
            if (!rt->boot_chime_prepared) {
                rt->boot_chime_prepared = true;
                rt->boot_chime_wait_frames = 1;
                return false;
            }
            if (rt->boot_chime_wait_frames > 0) {
                --rt->boot_chime_wait_frames;
                return false;
            }
            rt->boot_chime_prepared = false;
            const std::vector<int16_t> pcm = application::synthesize_boot_chime_pcm();
            if (pcm.empty()) return true;
            const int frames = static_cast<int>(pcm.size() / application::kBootChimeChannels);
            EM_ASM({
                if (typeof window.__xcPlayBootChime === "function") {
                    var ptr = $0 | 0;
                    var fr = $1 | 0;
                    var sr = $2 | 0;
                    if (ptr > 0 && (ptr & 1) === 0 && fr > 0 && sr > 0) {
                        var start = ptr >> 1;
                        var len = fr * 2;
                        if (start + len <= HEAP16.length) {
                            var copy = HEAP16.subarray(start, start + len).slice();
                            window.__xcPlayBootChime(ptr, fr, sr, copy);
                        }
                    }
                }
            }, pcm.data(), frames, application::kBootChimeSampleRate);
            return true;
        },
        [rt] {
            stop_tizen_boot_chime(rt);
        });
    rt->app->set_nonblocking_wait(true);
    rt->app->start_gamepads();
    rt->app->load_home();
    if (rt->diag_enabled) install_js_hooks();
    rt->started_seconds = emscripten_get_now() / 1000.0;
    rt->synced_conf_gen = 0;
    rt->last_conf_sync_s = rt->started_seconds;
    rt->ready = true;
    LOGI("main", "OpenXCloud Tizen starting (release %s, debug=%s)", rt->platform->release().c_str(),
         rt->diag_enabled ? "on" : "off");
}

void main_loop(void *arg) {
    Runtime *rt = static_cast<Runtime *>(arg);
    if (!rt) return;
    if (!rt->ready) {
        if (rt->init_failed) return;
        if (EM_ASM_INT({ return window.__xcConfLoaded ? 1 : 0; }) == 0) return;
        if (rt->app || rt->window) return;
        initialize_runtime(rt);
        if (!rt->ready) {
            rt->init_failed = true;
            EM_ASM({
                if (window.__xcHideBootSplash) window.__xcHideBootSplash();
            });
            emscripten_cancel_main_loop();
            return;
        }
    }

    rt->sink->pump();
    const double now = emscripten_get_now() / 1000.0;
    const double t = now - rt->started_seconds;
    const bool keep_running = rt->app->tick(t);
    if (!rt->boot_splash_hidden) {
        rt->boot_splash_hidden = true;
        rt->last_worker_prewarm_s = now;
        EM_ASM({
            if (window.__xcHideBootSplash) window.__xcHideBootSplash();
        });
    }
    if (rt->diag_enabled) {
        EM_ASM({
            if (window.xcAfterFrame) window.xcAfterFrame();
        });
    }
    if (!keep_running) {
        destroy_runtime(rt);
        EM_ASM({
            var finished = false;
            function finishExit() {
                if (finished) return;
                finished = true;
                if (window.xcExit) window.xcExit();
            }
            setTimeout(finishExit, 1500);
            try {
                if (typeof FS !== "undefined" && FS.syncfs) {
                    FS.syncfs(false, function() { finishExit(); });
                } else {
                    finishExit();
                }
            } catch (e) {
                finishExit();
            }
        });
        emscripten_cancel_main_loop();
        return;
    }
    // Pre-warm up to two spare Workers one at a time after the first UI paint, only while all
    // existing unused Workers are loaded and running+unused stays below 12, so common actions
    // avoid runtime Worker startup without adding boot-time Workers.
    if (rt->boot_splash_hidden && rt->worker_prewarm_count < 2 &&
        (now - rt->last_worker_prewarm_s) >= 0.25) {
        rt->last_worker_prewarm_s = now;
        const int warmed = EM_ASM_INT({
            var pt = (typeof PThread !== "undefined") ? PThread
                   : ((typeof Module !== "undefined" && Module && Module.PThread) ? Module.PThread : null);
            if (!pt || typeof pt.allocateUnusedWorkers !== "function") return 0;
            var unused = pt.unusedWorkers || [];
            var running = pt.runningWorkers || [];
            if (running.length + unused.length >= 12) return 0;
            for (var i = 0; i < unused.length; i++) {
                if (!unused[i] || unused[i].loaded !== true) return 0;
            }
            pt.allocateUnusedWorkers(1);
            return 1;
        });
        if (warmed) rt->worker_prewarm_count++;
    }
    if (rt->storage) {
        const uint64_t cur_gen = rt->storage->write_generation();
        if (cur_gen != rt->synced_conf_gen && (now - rt->last_conf_sync_s) >= 3.0) {
            const int started = EM_ASM_INT({
                if (window.__xcConfSyncing) return 0;
                window.__xcConfSyncing = true;
                FS.syncfs(false, function() { window.__xcConfSyncing = false; });
                return 1;
            });
            if (started) {
                rt->synced_conf_gen = cur_gen;
                rt->last_conf_sync_s = now;
            }
        }
    }
}

}  // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void xc_tizen_debug_gamepad(int index, int present, int buttons, int lx, int ly, int rx,
                                                            int ry, int lt, int rt, int playstation) {
    if (!g_runtime || !g_runtime->diag_enabled || !g_runtime->gamepads) return;
    GamepadState state;
    state.buttons = static_cast<uint16_t>(buttons & 0xFFFF);
    state.lx = static_cast<int16_t>(std::clamp(lx, -32767, 32767));
    state.ly = static_cast<int16_t>(std::clamp(ly, -32767, 32767));
    state.rx = static_cast<int16_t>(std::clamp(rx, -32767, 32767));
    state.ry = static_cast<int16_t>(std::clamp(ry, -32767, 32767));
    state.lt = static_cast<uint16_t>(std::clamp(lt, 0, 65535));
    state.rt = static_cast<uint16_t>(std::clamp(rt, 0, 65535));
    g_runtime->gamepads->inject(index, state, present != 0, playstation != 0, present ? "Debug Pad" : "");
}

extern "C" EMSCRIPTEN_KEEPALIVE void xc_tizen_debug_state() {
    if (!g_runtime || !g_runtime->diag_enabled || !g_runtime->app || !g_runtime->platform) return;
    const std::string json = build_diag_json(*g_runtime->app, *g_runtime->platform);
    EM_ASM({
        window.__xcDiagState = UTF8ToString($0);
    }, json.c_str());
}

extern "C" EMSCRIPTEN_KEEPALIVE int xc_tizen_debug_native_sockets() {
    if (!g_runtime || !g_runtime->diag_enabled) return 0;
    return tizen::native_sockets_available_here() ? 1 : 0;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    install_posix_log();
    ports::set_log_debug(false);
    g_runtime = new Runtime();
    EM_ASM({
        window.__xcConfLoaded = 0;
        window.__xcConfError = "";
        try {
            if (!FS.analyzePath("/conf").exists) {
                try {
                    FS.mkdir("/conf");
                } catch (mkdirError) {
                    if (!FS.analyzePath("/conf").exists) throw mkdirError;
                }
            }
            FS.mount(FS.filesystems.IDBFS, {}, "/conf");
            FS.syncfs(true, function(err) {
                window.__xcConfLoaded = 1;
                window.__xcConfError = err ? String(err) : "";
            });
        } catch (e) {
            window.__xcConfLoaded = 1;
            window.__xcConfError = String(e);
        }
    });
    emscripten_set_main_loop_arg(main_loop, g_runtime, 0, 1);
    return 0;
}

#endif  // defined(__EMSCRIPTEN__)
