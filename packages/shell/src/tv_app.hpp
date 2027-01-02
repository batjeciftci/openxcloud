// Shared platform-agnostic TV shell App interface and supporting state.
#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <sstream>
#include <string>
#include <thread>
#include <SDL2/SDL.h>
#include "diagnostics_local.hpp"
#include "diagnostics_protocol.hpp"
#include "virtual_input.hpp"
#include "artwork.hpp"
#include "boot_intro.hpp"
#include "i18n.hpp"
#include "launch_guards.hpp"
#include "motion.hpp"
#include "screens.hpp"
#include "ui.hpp"
#include "audio_decoder.hpp"
#include "stream.hpp"
#include "stream_session_adapter.hpp"
#include "artwork_client.hpp"
#include "auth.hpp"
#include "catalog.hpp"
#include "http.hpp"
#include "xbox_protocol.hpp"
#include "update_client.hpp"
#include "controller_input_router.hpp"
#include "account_roster_store.hpp"
#include "favorites_store.hpp"
#include "file_storage.hpp"
#include "scoped_storage.hpp"
#include "settings_store.hpp"
#include "application/account_roster_policy.hpp"
#include "application/art_lookahead.hpp"
#include "application/background_policy.hpp"
#include "application/catalog_use_case.hpp"
#include "application/companion_protocol.hpp"
#include "application/connected_controllers.hpp"
#include "application/diagnostic_card.hpp"
#include "application/frame_policy.hpp"
#include "application/google_cast_policy.hpp"
#include "application/guide_chord.hpp"
#include "application/runtime_events.hpp"
#include "application/screenshot_policy.hpp"
#include "application/navigation.hpp"
#include "application/spatial_navigation.hpp"
#include "application/preview_identity.hpp"
#include "application/reconnect_policy.hpp"
#include "application/remote_pad.hpp"
#include "application/session_use_case.hpp"
#include "application/shell_focus.hpp"
#include "application/social_enrichment.hpp"
#include "application/stream_hud.hpp"
#include "application/stream_menu.hpp"
#include "application/stream_profile.hpp"
#include "application/settings.hpp"
#include "application/sign_in_use_case.hpp"
#include "application/startup_cache.hpp"
#include "application/toast.hpp"
#include "application/ui_automation.hpp"
#include "application/update_check.hpp"
#include "domain/input.hpp"
#include "ports/artwork_port.hpp"
#include "ports/auth_port.hpp"
#include "ports/clock_port.hpp"
#include "ports/companion_port.hpp"
#include "ports/console_control_port.hpp"
#include "ports/diagnostics_port.hpp"
#include "ports/google_cast_port.hpp"
#include "ports/http_port.hpp"
#include "ports/media_ports.hpp"
#include "ports/platform_port.hpp"
#include "ports/social_port.hpp"
#include "ports/storage_port.hpp"
#include "ports/update_port.hpp"
#include "ports/window_port.hpp"

#include "account_switch_state.hpp"
#include "app_worker.hpp"
#include "background_write_gate.hpp"
#include "tv_app_support.hpp"

namespace xs::tv::app_detail {

// Event-only mailbox from the game/session and input sides to the shell runtime.
namespace shell_event {
using application::ShellEvent;
constexpr uint32_t kSession = application::shell_event_bit(ShellEvent::SessionEvent);
constexpr uint32_t kOpenMenu = application::shell_event_bit(ShellEvent::ShellOpenRequest);
constexpr uint32_t kCoop = application::shell_event_bit(ShellEvent::CoopEvent);
constexpr uint32_t kStreamStarted = application::shell_event_bit(ShellEvent::StreamStarted);
constexpr uint32_t kCompanion = application::shell_event_bit(ShellEvent::CompanionEvent);
constexpr uint32_t kGoogleCast = application::shell_event_bit(ShellEvent::GoogleCastEvent);
}  // namespace shell_event

class App {

public:
    App(ports::PlatformPort &platform, ports::GamepadBackendPort &gamepads, ports::AuthPort &auth,
        ports::ConsoleControlPort &console_control, application::SignInUseCase &sign_in,
        application::CatalogUseCase &catalog,
        application::SessionUseCase &session_use_case, StreamSessionAdapter &stream_adapter,
        ports::StoragePort &storage, storage::ScopedStoragePort &account_storage, ports::ClockPort &clock,
        ports::WindowPort &window, ports::HttpPort &http,
        ports::ArtworkPort &artwork, ports::MediaSinkPort &sink, ports::UpdatePort &update_port, ui::Ui &ui,
        diagnostics::LocalDiagnostics *diagnostics, VirtualInputSource *virtual_input,
        std::string platform_release, std::string current_version, ports::SocialPort *social = nullptr,
        ports::CompanionPort *companion = nullptr, ports::GoogleCastPort *google_cast = nullptr);
    ~App();
    enum class Screen { BootIntro, SignIn, Busy, Home, Library, Consoles, GameDetail, Settings, Pair, Streaming, CompanionController, GoogleCastController, Error };
    static const char *screen_id(Screen s);
    void set_boot_chime_hooks(std::function<void()> prepare, std::function<bool()> try_play,
                              std::function<void()> stop);
    // Optional hook invoked on the UI thread after SDL_RENDER_DEVICE_RESET clears GPU textures.
    void set_render_reset_hook(std::function<void()> hook);
    // Optional post-draw hook invoked inside App::draw(Screen::Streaming) and
    // Screen::CompanionController right before SDL_RenderPresent (e.g. Android touch overlay).
    void set_stream_overlay_hook(std::function<void(SDL_Renderer *)> hook);
    // Optional callback notified on the UI thread when entering/leaving Screen::CompanionController.
    void set_companion_controller_change_callback(std::function<void(bool)> cb);
    // Optional callback notified on the UI thread when entering/leaving Screen::GoogleCastController.
    void set_google_cast_controller_change_callback(std::function<void(bool)> cb);
    // Optional callback notified on the UI thread when entering/leaving foreground Screen::Streaming.
    void set_streaming_change_callback(std::function<void(bool)> cb);
    // Optional main-thread SDL event pre-hook; returns true when the platform consumed the event.
    void set_event_filter_hook(std::function<bool(const SDL_Event &)> hook);
    // Marks a newly decoded single-surface video frame ready and pushes a coalesced UI wake.
    void mark_video_frame_ready();
    void request_stream_overlay_redraw();
    // Re-syncs renderer state and live PiP display rect after viewport size or safe-inset changes.
    void on_viewport_changed();
    bool stream_menu_open() const {
        return menu_open_atomic_.load(std::memory_order_acquire);
    }
    bool stream_pad_lost_overlay_open() const {
        return stream_pad_lost_overlay_.load(std::memory_order_acquire);
    }
    bool stream_idle_warning_open() const {
        return stream_idle_kick_atomic_.load(std::memory_order_acquire) > 0;
    }
    bool stream_external_bar_visible() const {
        return platform_.external_display_active() &&
               !menu_open_atomic_.load(std::memory_order_acquire) &&
               !stream_pad_lost_overlay_.load(std::memory_order_acquire) &&
               stream_idle_kick_atomic_.load(std::memory_order_acquire) <= 0;
    }
    bool stream_post_menu_frame_presented() const {
        return stream_non_menu_present_seq_.load(std::memory_order_acquire) !=
               stream_menu_closed_at_seq_.load(std::memory_order_acquire);
    }
    bool companion_controller_active() const {
        return companion_controller_active_.load(std::memory_order_acquire);
    }
    bool companion_controller_confirm_open() const {
        return companion_controller_confirm_open_.load(std::memory_order_acquire);
    }
    bool companion_controller_post_confirm_frame_presented() const {
        return controller_non_confirm_present_seq_.load(std::memory_order_acquire) !=
               controller_confirm_closed_at_seq_.load(std::memory_order_acquire);
    }
    bool google_cast_controller_active() const {
        return google_cast_controller_active_.load(std::memory_order_acquire);
    }
    bool google_cast_controller_confirm_open() const {
        return google_cast_controller_confirm_open_.load(std::memory_order_acquire);
    }
    bool google_cast_controller_post_confirm_frame_presented() const {
        return google_cast_non_confirm_present_seq_.load(std::memory_order_acquire) !=
               google_cast_confirm_closed_at_seq_.load(std::memory_order_acquire);
    }
    void load_home();
    void panic();
    void request_ui_screenshot(std::function<void(diagnostics::DiagnosticImage, std::string)> done);
    diagnostics::DiagnosticImage capture_full_screenshot(std::string &error);
    ports::DiagnosticState build_diagnostics_state();
    bool tick(double t);
    // Emscripten/browser main loop must return to the JS event loop every frame.
    void set_nonblocking_wait(bool enabled);
    void set_pointer_logical(int lx, int ly);
    void set_pointer_from_window(int wx, int wy, Uint32 window_id);
    void click_pointer_logical(int lx, int ly);
    void scroll_pointer_logical(float dy_logical, bool track_momentum = true);
    void end_scroll_pointer();
    void cancel_scroll_momentum();
    void handle_touch_swipe(UiAction action);
    void click_hit_target(int hit_id);
    bool touch_input_mode() const { return touch_input_mode_.load(std::memory_order_acquire); }
    void virtual_stream_action(UiAction action);
    void dispatch_virtual_input(const ports::InputEvent &ev);
    void mark_ui_dirty() { ui_dirty_.store(true, std::memory_order_release); }
    void clear_pointer_hover();
    void refresh_settings_rows();
    void refresh_input_live_locked();
    void set_app_background(bool background);
    void refresh_input_live();
    void on_stream_created(Stream *stream);
    void request_refresh();
    application::ControllerInputUpdate update_pad_input(int index, const GamepadState &raw, bool present,
                                                        const std::string &name, bool playstation);
    application::ControllerInputState::Snapshot active_input_snapshot() const;
    struct DecodedArt {
        std::string key;
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };
    void art_decode_loop();
    bool stop_art_decoder();
    void start_gamepads();
    void drain_pad_ui();
    void shutdown();
    bool has_detached_threads() const { return detached_teardown_; }

private:
    bool handle_sdl_event(const SDL_Event &e);
    void handle_render_device_reset();
    Screen current();
    void set_screen(Screen s);
    void prepare_boot_chime();
    bool try_play_boot_chime();
    void stop_boot_chime();
    bool finish_boot_intro_locked();
    void set_boot_target_screen_locked(Screen s);
    void run(std::function<void()> job, const std::string &busy_title, bool stop_session = true,
             bool show_log = false, const ui::BusyLaunchMeta *launch_meta = nullptr,
             bool error_show_log = false, std::string busy_detail = {});
    void start_worker_run(std::function<void()> job, std::string busy_title, bool stop_session, bool show_log,
                          std::optional<ui::BusyLaunchMeta> launch_meta, bool error_show_log,
                          std::string busy_detail = {});
    bool defer_ui_worker_transition(std::function<void()> continuation, bool wait_social = false);
    bool queue_ui_worker_transition(std::function<void()> &continuation, bool wait_social = false);
    bool drain_before_exit();
    void on_key(UiAction k);
    void stream_key(const SDL_KeyboardEvent &k, bool down);
    void flush_releases();
    void set_pad(uint16_t buttons);
    void set_pad_locked(uint16_t buttons);
    void release_pad();
    void release_pad_locked();
    void maybe_refresh();
    bool process_streaming_frame(double t);
    bool process_shell_frame(double t, bool toast_due);
    bool stream_shell_active() const;
    bool pip_visible_locked(Screen screen) const;
    void service_stream_events();
    void service_coop_notice(bool reset = false);
    void service_stream_pad_watch();
    void sync_stream_toasts(bool advance);
    bool stream_hint_suppressed() const {
        return ports::should_bypass_controller_preflight(platform_.capabilities()) &&
               physical_pads_mask_.load(std::memory_order_acquire) == 0;
    }
    void refresh_stream_wait(application::FrameWaitInputs &in);
    void request_shell_event(uint32_t bits);
    void on_session_wake();
    void note_guide_hold_input();
    void reset_guide_detectors();
    void guide_timer_loop();
    bool stop_guide_timer();
    void set_menu_open(bool open);
    void open_stream_menu();
    void open_stream_menu_end_confirm();
    void start_social_worker_locked();
    void cancel_social_jobs();
    void quiesce_social_worker();
    bool stop_social_worker();
    void maybe_fetch_achievements_locked();
    void maybe_fetch_friends_locked();
    void maybe_fetch_playtime_locked(const Game &game);
    void maybe_fetch_own_presence_locked();
    void refresh_social_recency_locked();
    void switch_guide_tab_locked(int tab);
    void switch_stream_menu_tab_locked(int tab);
    const AchievementSummary *find_running_game_achievement_locked() const;
    void sync_accessibility_locked();
    bool sync_ui_scale_viewport_locked();
    void mark_stream_dirty() { stream_dirty_.store(true, std::memory_order_release); }
    SDL_Texture *art_texture(const std::string &product_id, bool hero) const;
    static bool has_display_name(const Game &t);
    static std::string game_label(const Game &t);
    static std::string console_label(const Console &c);
    static std::string tile_label(const screens::TitleTile &t);
    screens::TitleTile make_tile(const Game &t) const;
    static bool apply_meta_to_game(Game &g, const TitleMeta &m);
    static void apply_meta_to_tile(screens::TitleTile &tile, const TitleMeta &m);
    const Game *find_game_by_id_locked(const std::string &id) const;
    int first_row_in_group_locked(int g) const;
    void sync_settings_selection_locked();
    void refresh_shell_locked();
    void normalize_shell_focus_locked();
    void rebuild_home_tiles_locked();
    application::LibraryGridLayout library_grid_layout_locked() const;
    void apply_filter_locked();
    void set_titles(const std::vector<Game> &titles);
    void set_consoles(const std::vector<Console> &consoles);
    void open_guide_overlay_locked();
    void open_profile_overlay_locked();
    void open_home_locked();
    void open_library_locked(bool search_ready = false);
    void open_library_search_locked();
    void open_consoles_locked();
    void open_settings_locked();
    void close_settings_locked();
    void load_favorites_locked();
    bool toggle_favorite_locked(const GameId &id);
    void cycle_library_sort_locked();
    void cycle_library_genre_locked();
    void toggle_library_facet_locked(int facet);
    void clear_library_query_locked();
    void activate_header_locked(int cursor, std::unique_lock<std::mutex> &lock);
    void activate_guide_locked(int f, std::unique_lock<std::mutex> &lock);
    void activate_profile_item_locked(const application::ProfileRowItem &item, std::unique_lock<std::mutex> &lock);
    void sync_shell_accounts_locked();
    void record_active_account_profile(const PlayerProfile &p);
    std::string recoverable_switch_account_id_locked() const;
    void switch_account(std::string target_id, bool record_recovery = true);
    void cancel_signin_return();
    void finish_account_switch_cancel();
    void start_add_account();
    void cancel_add_account();
    void finish_add_account_cancel();
    void job_add_account();
    void reset_account_views_and_art();
    bool shell_animating_locked(Screen s, double t) const;
    void sync_motion_tier_locked();
    int64_t toast_remaining_ms_locked() const;
    void wake_ui();
    void wake_ui_controller();
    bool shell_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    bool shell_header_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    void switch_top_shell_section_locked(int dir);
    void home_key(UiAction k);
    void library_key(UiAction k);
    void consoles_key(UiAction k);
    void detail_key(UiAction k);
    void preflight_key(UiAction k);
    void open_game_detail(const Game &t);
    void close_game_detail_locked();
    void quick_launch_focused();
    void resume_preflight_launch();
    bool modal_owns_input_locked() const;
    void clamp_portable_scroll_offsets_locked();
    void set_touch_input_mode(bool enabled);
    bool apply_portable_scroll_delta_locked(float dy_logical);
    void cancel_scroll_momentum_locked();
    void step_scroll_momentum(double now_s);
    void dispatch_pointer(int hit_id);
    void set_ndl_display_rect(const screens::PipRect &r);
    void set_ndl_fullscreen();
    void enter_pip_browse();
    void resume_session();
    bool try_resume_target(const application::SessionTarget &requested);
    void connect_cloud(const Game &t, bool bypass_preflight = false);
    void connect_console(const Console &c, bool bypass_preflight = false);
    void restart_stream();
    void restart_console(ConsoleId console_id);
    void sync_controller_settings();
    void sync_display_mode_from_window_locked();
    void apply_language();
    void cycle_setting(int dir);
    void cycle_controller_setting(int dir);
    void return_to_settings();
    void open_controllers();
    void open_settings();
    void restore_defaults();
    void apply_cycle_settings_locked(int dir, std::unique_lock<std::mutex> &lock);
    bool companion_sender_enabled() const {
#if defined(XC_ENABLE_COMPANION_SENDER) && !XC_ENABLE_COMPANION_SENDER
        return false;
#else
        return companion_ != nullptr && platform_.capabilities().supports_companion_sender;
#endif
    }
    bool companion_receiver_enabled() const {
        return companion_ != nullptr && platform_.capabilities().supports_companion_receiver;
    }
    bool companion_receiver_active_setting() const {
        return settings_.effective_companion_receiver(companion_receiver_enabled());
    }
    bool google_cast_supported() const {
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
        return google_cast_ != nullptr && platform_.capabilities().supports_google_cast;
#else
        return false;
#endif
    }
    bool google_cast_enabled() const {
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
        return is_google_cast_enabled(true, google_cast_supported(), settings_.feature_flags());
#else
        return false;
#endif
    }
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
    std::string resolved_google_cast_app_id_locked() const;
    void init_google_cast();
    void shutdown_google_cast(bool &detached);
    void set_google_cast_background(bool background);
    void on_experimental_google_cast_disabled_locked();
    void sync_google_cast_modal_anim_atomic_locked();
    void open_google_cast_modal_for_game(const Game &game);
    void open_google_cast_modal_for_console(const Console &console);
    void close_google_cast_modal_locked();
    void start_google_cast_discover();
    void start_google_cast_launch(const cast::CastDevice &device);
    void enqueue_google_cast_stop_async();
    void stop_google_cast_session(bool return_to_home = true);
    void service_google_cast_events();
    bool google_cast_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    bool google_cast_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock);
    void google_cast_controller_key(UiAction k);
    bool google_cast_controller_pointer(int hit_id);
#else
    void init_google_cast() {}
    void shutdown_google_cast(bool &) {}
    void set_google_cast_background(bool) {}
    void on_experimental_google_cast_disabled_locked() {}
    void open_google_cast_modal_for_game(const Game &) {}
    void open_google_cast_modal_for_console(const Console &) {}
    void close_google_cast_modal_locked() {}
    void stop_google_cast_session(bool = true) {}
    void service_google_cast_events() {}
    bool google_cast_modal_key_locked(UiAction, std::unique_lock<std::mutex> &) { return false; }
    bool google_cast_modal_pointer_locked(int, std::unique_lock<std::mutex> &) { return false; }
    void google_cast_controller_key(UiAction) {}
    bool google_cast_controller_pointer(int) { return false; }
#endif
    void init_companion();
    void shutdown_companion(bool &detached);
    void sync_companion_receiver_state();
    void set_companion_background(bool background);
    void wipe_companion_state(bool reset_receiver_setting);
    void service_companion_events();
    void poll_companion_rpc();
    void apply_tv_pair_modal_info_locked(const companion::PairingSessionInfo &info, int paired_count,
                                         bool receiver_active);
    void tick_tv_pair_modal_countdown();
    void open_tv_companion_pair_modal();
    bool close_tv_companion_pair_modal_locked();
    bool tv_pair_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    bool tv_pair_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock);
    void tick_tv_approval_modal_countdown();
    bool close_tv_approval_modal_locked();
    void cancel_tv_approval_prompt();
    companion::ApprovalEligibility approval_eligibility_locked() const;
    bool tv_approval_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    bool tv_approval_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock);
    void open_cast_modal(bool auto_scan = true);
    void close_cast_modal_locked();
    void sync_cast_modal_anim_atomic_locked();
    void start_cast_discover();
    void start_cast_pair(const std::string &host, uint16_t port, const std::string &pin);
    void start_cast_approval_pair(const std::string &tv_id, const std::string &tv_label,
                                  const std::string &host, uint16_t port);
    void start_cast_forget_tv(const std::string &tv_id);
    void start_controller_bind(const std::string &tv_id, const std::string &tv_label);
    void start_controller_unbind_async(const std::string &tv_id, uint32_t bind_id);
    void exit_companion_controller(bool send_tcp_unbind, bool return_to_home = true);
    void companion_controller_key(UiAction k);
    bool companion_controller_pointer(int hit_id);
    bool cast_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    bool cast_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock);
    bool handle_cast_modal_text_key(const SDL_KeyboardEvent &k);
    void sync_cast_modal_peers_locked();
    companion::TvStatusSnapshot companion_build_status();
    std::string companion_tv_label() const;
    std::string companion_device_label() const;
    static const char *update_dialog_name(int kind);
    static const char *update_dialog_modal_name(int kind);
    bool toast_visible_locked() const;
    void update_toast_clock();
    void close_update_dialog_locked();
    void open_diagnostics_dialog_locked();
    void close_diagnostics_dialog_locked();
    void request_quit_confirm();
    void request_quit_confirm_locked();
    bool handle_quit_confirm_key_locked(UiAction k);
    bool handle_quit_confirm_pointer_locked(int hit_id);
    void open_rollback_dialog_locked();
    void close_rollback_dialog_locked();
    void activate_rollback_dialog_locked(std::unique_lock<std::mutex> &lock);
    void record_diagnostic_error_locked(const std::string &stage, const std::string &raw_error);
    std::string build_diagnostic_card_locked() const;
    void apply_update_result_dialog_locked(const application::UpdateCheckResult &result);
    void start_update_check(bool automatic);
    void start_manual_update_check();
    void poll_update_check();
    void poll_browser_launch();
    void launch_signin_browser();
    void poll_signin_browser_launch();
    void maybe_auto_update_check();
    void activate_update_dialog_locked(std::unique_lock<std::mutex> &lock);
    void activate_settings_action_locked(std::unique_lock<std::mutex> &lock);
    void settings_key(UiAction k);
    void settings_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    std::vector<std::string> connected_pad_names();
    void job_refresh_bt();
    void start_bt_scan();
    void job_scan_bt();
    void pair_key(UiAction k);
    void connect_pair(const screens::PairDevice &d);
    void job_pair_bt(const screens::PairDevice &d);
    void connect_bt(const screens::PairDevice &d);
    void job_connect_bt(const screens::PairDevice &d);
    void disconnect_bt(const screens::PairDevice &d);
    void job_disconnect_bt(const screens::PairDevice &d);
    void unpair_bt(const std::string &name, const std::string &address);
    void job_unpair_bt(const std::string &name, const std::string &address);
    std::string home_hero_product_id_locked() const;
    struct ArtNeed {
        std::string product_id;
        bool hero = false;
    };
    std::vector<ArtNeed> collect_art_needs_locked() const;
    std::set<std::string> visible_art_keys_locked() const;
    void refresh_art_pointers_locked();
    void evict_art_locked();
    void request_visible_art_locked(bool force = false);
    void update_art();
    void sign_out();
    std::string effective_locale() const;
    StreamOptions make_stream_options(bool console);
    void job_home();
    void load_fresh_home_for_profile(PlayerProfile p, bool needs_profile,
                                     std::chrono::steady_clock::time_point startup_started,
                                     long long cache_read_ms, uint32_t job_epoch);
    void job_startup_refresh(std::chrono::steady_clock::time_point startup_started, std::string cached_picture_url,
                             uint32_t background_epoch);
    void job_fetch_avatar(std::string picture_url, uint32_t background_epoch);
    std::string fetch_gamerpic(const std::string &picture_url, uint32_t background_epoch);
    void publish_home_locked(const PlayerProfile &p, const std::vector<Game> &titles,
                             const std::vector<Console> &consoles, bool initial,
                             const std::string *avatar);
    void clear_account_state_locked();
    BackgroundWriteLease admit_cache_write(uint32_t background_epoch, bool require_active_gate);
    bool save_startup_cache(const PlayerProfile &p, const std::vector<Game> &titles,
                            const std::vector<Console> &consoles, uint32_t background_epoch,
                            bool require_active_gate);
    bool save_startup_avatar(const std::string &pic, uint32_t background_epoch, bool require_active_gate);
    bool clear_startup_cache(uint32_t background_epoch, bool require_active_gate);
    void handle_startup_refresh_failure(application::StartupRefreshOutcome outcome, bool cached_home_visible,
                                        uint32_t background_epoch, const std::string &detail = {});
    void apply_pending_home_refresh();
    application::SessionActivity session_activity_locked() const;
    bool shell_background_visible_locked() const;
    void refresh_background_gate();
    void suspend_background_work();
    void resume_background_work();
    void begin_background_join();
    void end_background_join();
    void quiesce_shell_background_for_session();
    bool startup_background_cancelled(uint32_t background_epoch) const;
    void defer_startup_refresh_locked();
    void service_deferred_background_work();
    bool spawn_startup_background_locked(std::function<void(uint32_t)> task);
    bool start_startup_background(std::function<void(uint32_t)> task);
    void stop_startup_background();
    void abort_started_session();
    void finish_stream_start(bool cloud, const ConsoleId &console_id, const std::string &desc);
    void job_connect_cloud(const Game &t);
    void job_restart_console(const ConsoleId &console_id);
    void job_connect_console(const Console &c);
    void mask_pixel_rect(std::vector<uint8_t> &pixels, int w, int h, int lx, int ly, int lw, int lh);
    void capture_pending_ui_screenshot(Screen screen);
    void draw(Screen screen, double t);
    void show_error(const std::string &title, const std::string &msg, const char *ok_label = "Try again",
                    const char *alt_label = nullptr);
    void set_failure_title(const std::string &title);
    void set_busy(const std::string &title, const std::string &detail);
    void finish_worker();
    void reap_finished_threads();
    void stop_stream(bool delete_session = true, bool preserve_reconnect = false);
    void sync_stream_keep_alive();
    void service_auto_reconnect();
    void launch_auto_reconnect_attempt();
    void cancel_auto_reconnect_locked(bool flush_deferred_delete = true);
    void dismiss_shell_modals_for_reconnect_locked();
    void enter_reconnect_busy_locked(bool cloud, const Game &game, const Console &console,
                                     const std::string &target_name, const std::string &detail);
    void show_stream_ended_error(bool cloud, bool console_disconnected, const std::string &detail,
                                 const Game &game, const Console &console);
    std::string format_reconnect_detail(int attempt, int max_attempts,
                                        const std::string &target_name) const;
    ports::PlatformPort &platform_;
    ports::GamepadBackendPort &gamepads_;
    ports::AuthPort &auth_;
    ports::ConsoleControlPort &console_control_;
    application::SignInUseCase &sign_in_;
    application::CatalogUseCase &catalog_;
    application::SessionUseCase &session_use_case_;
    StreamSessionAdapter &stream_adapter_;
    ports::StoragePort &storage_;
    storage::ScopedStoragePort &account_storage_;
    ports::ClockPort &clock_;
    ports::WindowPort &window_;
    ports::HttpPort &http_;
    ports::MediaSinkPort &sink_;
    const bool supports_1440p_;
    ports::UpdatePort &update_port_;
    ports::SocialPort *social_ = nullptr;
    ports::CompanionPort *companion_ = nullptr;
    ports::GoogleCastPort *google_cast_ = nullptr;
    ui::Ui &ui_;
    diagnostics::LocalDiagnostics *diagnostics_ = nullptr;
    VirtualInputSource *virtual_input_ = nullptr;
    std::string platform_release_;
    std::string current_version_;
    AppWorker worker_;
    std::thread::id ui_thread_id_;
    std::thread startup_bg_thread_;
    // Background task lock order: startup_bg_mutex_ -> background_gate_mutex_ -> m_.
    std::mutex startup_bg_mutex_;
    std::mutex background_gate_mutex_;
    BackgroundWriteTracker background_writes_;
    std::atomic<uint32_t> background_epoch_{0};
    std::atomic<bool> startup_bg_done_{true};
    std::atomic<bool> background_allowed_{true};
    std::atomic<bool> background_suspended_{false};
    std::atomic<bool> background_join_blocked_{false};
    struct PendingHomeRefresh {
        PlayerProfile profile;
        std::vector<Game> titles;
        std::vector<Console> consoles;
        bool valid = false;
    };
    std::mutex startup_pending_mutex_;
    PendingHomeRefresh startup_pending_;
    bool startup_refreshing_ = false;
    std::atomic<bool> startup_refresh_deferred_{false};
    std::chrono::steady_clock::time_point startup_refresh_started_{};
    std::string startup_refresh_cached_picture_url_;
    std::atomic<bool> ui_dirty_{true};
    bool nonblocking_wait_ = false;
    bool detached_teardown_ = false;
    std::atomic<bool> ui_wake_pending_{false};
    std::thread update_thread_;
    std::thread browser_thread_;
    std::atomic<bool> update_thread_done_{true};
    std::atomic<bool> browser_thread_done_{true};
    std::atomic<bool> browser_running_{false};
    std::atomic<bool> browser_result_pending_{false};
    std::atomic<int> browser_launch_kind_{0};  // 0 = update, 1 = rollback
    bool browser_result_ = false;
    std::atomic<bool> signin_browser_result_pending_{false};
    bool signin_browser_ok_ = false;
    bool signin_browser_copied_ = false;
    std::string signin_browser_code_;
    std::atomic<bool> update_check_running_{false};
    std::atomic<bool> update_result_pending_{false};
    std::mutex update_mutex_;
    bool update_result_ready_ = false;
    application::UpdateCheckResult update_result_;
    bool update_result_auto_ = false;
    bool manual_check_pending_ = false;
    int update_dialog_ = screens::update_dialog::kNone;
    int update_dialog_focus_ = 0;
    std::string update_latest_version_;
    std::string update_dialog_url_;
    std::string update_release_notes_;
    bool rollback_dialog_ = false;
    int rollback_dialog_focus_ = 1;  // 0 = Open Releases, 1 = Close (safe default)
    std::string rollback_version_;
    bool rollback_browser_error_ = false;
    bool diagnostics_dialog_ = false;
    std::string diagnostics_card_text_;
    std::string last_diag_stage_ = "idle";
    std::string last_diag_error_;
    bool auto_update_attempted_ = false;
    std::string auto_notified_version_;
    application::ToastState toasts_;
    std::mutex m_;
    Screen screen_ = Screen::Busy;
    screens::SignIn signin_;
    screens::Shell shell_;
    screens::Home home_;
    screens::LibraryState library_;
    screens::ConsolesState consoles_view_;
    screens::GameDetailState detail_;
    Game detail_game_;
    Screen detail_return_screen_ = Screen::Home;
    ui::ControllerPreflightState preflight_state_;
    std::atomic<bool> preflight_open_{false};
    Game preflight_game_;
    Console preflight_console_;
    std::atomic<bool> preflight_auto_resume_{false};
    std::vector<Game> recent_titles_;
    std::vector<Game> library_titles_;
    std::vector<Game> all_titles_;
    std::vector<GameId> favorite_order_;
    std::unordered_set<GameId> favorites_;
    uint64_t favorites_version_ = 0;
    AccountRoster roster_;
    std::atomic<bool> add_account_active_{false};
    std::string add_account_prev_id_;
    std::string add_account_staging_id_;
    AccountSwitchTransitionState account_switch_;
    std::atomic<bool> clear_art_textures_pending_{false};
    std::vector<Console> consoles_;
    screens::PairState pair_state_;
    screens::TvCompanionPairState tv_pair_modal_;
    screens::TvApprovalModalState tv_approval_modal_;
    screens::CastModalState cast_modal_;
    std::atomic<bool> cast_modal_open_atomic_{false};
    std::atomic<bool> cast_modal_animating_atomic_{false};
    std::atomic<bool> companion_resync_pending_{false};
    std::atomic<bool> companion_wipe_pending_{false};
    int tv_pair_last_shown_s_ = -1;
    int tv_approval_last_shown_s_ = -1;
    int64_t tv_approval_opened_ms_ = 0;
    std::vector<companion::DiscoveredTv> last_discovered_tvs_;
    using CompanionRpcKind = companion::CompanionRpcOp;
    enum class CompanionRpcDispatch : uint8_t { StartNow, QueuedAfterScan, Busy };
    CompanionRpcDispatch schedule_or_preempt_companion_rpc(CompanionRpcKind kind,
                                                           std::function<void()> launch);
    struct CompanionRpcResult {
        CompanionRpcKind kind = CompanionRpcKind::Discover;
        uint32_t gen = 0;
        std::string tv_id;
        std::string tv_label;
        std::vector<companion::DiscoveredTv> discovered;
        std::optional<companion::PairedTv> paired_tv;
        companion::ControllerBindReply controller_bind_reply;
        bool transport_ok = true;
        std::string error_code;
        int retry_after_s = 0;
    };
    companion::CompanionControllerUiState companion_ctrl_;
    std::atomic<bool> companion_controller_active_{false};
    std::atomic<bool> companion_controller_confirm_open_{false};
    std::atomic<uint32_t> controller_non_confirm_present_seq_{0};
    std::atomic<uint32_t> controller_confirm_closed_at_seq_{0};
    std::function<void(bool)> companion_controller_change_cb_;
    std::thread companion_rpc_thread_;
    std::atomic<bool> companion_rpc_done_{true};
    std::atomic<bool> companion_rpc_running_{false};
    std::atomic<bool> companion_rpc_cancel_{false};
    std::atomic<bool> companion_rpc_shutdown_{false};
    std::atomic<uint8_t> companion_rpc_active_kind_{0};
    std::atomic<uint32_t> companion_rpc_gen_{0};
    std::mutex companion_rpc_mutex_;
    std::optional<CompanionRpcResult> companion_rpc_result_;
    std::optional<companion::ApprovalPendingInfo> companion_approval_pending_;
    uint32_t companion_approval_pending_gen_ = 0;
    std::function<void()> pending_companion_rpc_;

    // Native Google Cast picker, off-UI-thread discovery/launch RPC, and controller state.
    screens::GoogleCastModalState google_cast_modal_;
    std::atomic<bool> google_cast_modal_open_atomic_{false};
    std::atomic<bool> google_cast_modal_animating_atomic_{false};
    std::atomic<bool> google_cast_stop_pending_{false};
    std::vector<cast::CastDevice> last_google_cast_devices_;
    std::string google_cast_target_id_;
    std::string google_cast_target_title_;
    bool google_cast_target_home_mode_ = false;
    struct GoogleCastRpcResult {
        application::GoogleCastRpcOp kind = application::GoogleCastRpcOp::None;
        uint32_t gen = 0;
        bool ok = false;
        std::vector<cast::CastDevice> devices;
        std::string device_name;
        std::string title;
        cast::CastInputRoute input_route = cast::CastInputRoute::LocalUdp;
        std::string error;
    };
    application::GoogleCastControllerUiState google_cast_ctrl_;
    std::atomic<bool> google_cast_controller_active_{false};
    std::atomic<bool> google_cast_controller_confirm_open_{false};
    std::atomic<uint32_t> google_cast_non_confirm_present_seq_{0};
    std::atomic<uint32_t> google_cast_confirm_closed_at_seq_{0};
    std::function<void(bool)> google_cast_controller_change_cb_;
    std::thread google_cast_rpc_thread_;
    std::atomic<bool> google_cast_rpc_done_{true};
    std::atomic<bool> google_cast_rpc_running_{false};
    std::atomic<bool> google_cast_rpc_cancel_{false};
    std::atomic<bool> google_cast_rpc_shutdown_{false};
    std::atomic<uint8_t> google_cast_rpc_active_kind_{0};
    std::atomic<uint32_t> google_cast_rpc_gen_{0};
    std::mutex google_cast_rpc_mutex_;
    std::optional<GoogleCastRpcResult> google_cast_rpc_result_;
    std::optional<cast::CastSessionStatus> google_cast_status_update_;
    std::optional<cast::CastDevice> pending_google_cast_launch_;
    std::thread google_cast_stop_thread_;
    std::atomic<bool> google_cast_stop_done_{true};
    std::mutex google_cast_stop_mutex_;
    std::condition_variable google_cast_stop_cv_;
    bool google_cast_stop_worker_exit_ = false;
    bool google_cast_stop_work_pending_ = false;
    Screen settings_return_screen_ = Screen::Home;
    Screen pair_return_screen_ = Screen::Home;
    int settings_category_ = 0;
    bool settings_category_focus_ = false;
    bool settings_editing_ = false;
    int settings_scroll_px_ = 0;
    bool settings_touch_scroll_active_ = false;
    int guide_dock_focus_ = 0;
    int settings_confirm_action_ = 0;
    int settings_dialog_focus_ = 1;
    std::vector<screens::SettingRow> settings_rows_;
    int stream_confirm_ = 0;
    int stream_dialog_focus_ = 1;
    int pointer_x_ = 0, pointer_y_ = 0;
    bool pointer_active_ = false;
    bool cursor_shown_ = true;
    std::atomic<bool> touch_input_mode_{false};
    ui::ScrollMomentum scroll_momentum_;
    Screen scroll_momentum_screen_ = Screen::Home;
    std::chrono::steady_clock::time_point last_pointer_move_{};
    std::chrono::steady_clock::time_point stream_started_{};
    bool drew_stream_hint_ = false;
    std::atomic<bool> last_input_pad_{false};
    std::atomic<bool> last_input_ps_{false};
    std::atomic<uint8_t> physical_pads_mask_{0};
    std::atomic<uint8_t> physical_guide_mask_{0};
    std::atomic<uint8_t> physical_chord_mask_{0};
    std::vector<std::string> drawn_toast_lines_;
    // Shell-visible stream overlay state, cached on the main thread between events.
    std::vector<std::string> stream_toast_lines_;
    int64_t stream_toast_deadline_ms_ = -1;
    int stream_idle_kick_ = 0;
    std::atomic<int> stream_idle_kick_atomic_{0};
    int64_t last_shell_housekeeping_ms_ = 0;
    uint64_t stream_shell_ticks_ = 0;
    uint64_t stream_shell_draws_ = 0;
    uint64_t stream_session_checks_ = 0;
    bool stream_kind_cloud_ = true;
    ConsoleId stream_console_id_;
    Game stream_game_;
    Console stream_console_;
    application::AutoReconnectState reconnect_;
    bool reconnect_target_cloud_ = true;
    Game reconnect_target_game_;
    Console reconnect_target_console_;
    bool stream_keep_alive_active_ = false;
    std::atomic<int> stream_width_{1280}, stream_height_{720};
    bool session_overlay_ = false;
    std::atomic<bool> app_backgrounded_{false};
    bool app_paused_stream_ = false;
    std::string stream_desc_;
    std::string avatar_bytes_;
    bool avatar_dirty_ = false;
    SDL_Texture *avatar_ = nullptr;
    std::chrono::steady_clock::time_point code_deadline_{};
    std::string busy_title_, busy_detail_, err_title_, err_msg_, err_ok_label_, err_alt_label_;
    int err_focus_ = 0;
    bool busy_show_log_ = false, run_error_show_log_ = false, err_show_log_ = false;
    std::string failure_title_ = "Something went wrong";
    std::function<void()> on_error_ok_, on_error_alt_, on_error_back_;
    Stream *stream_ = nullptr;
    bool stream_modern_input_ = false;
    bool stream_local_coop_ = false;
    ui::StreamPadWatchState stream_pad_watch_;
    std::atomic<bool> stream_pad_lost_overlay_{false};
    bool drawn_pad_lost_ = false;
    uint32_t drawn_pad_lost_pointer_revision_ = 0;
    ui::BusyLaunchMeta busy_meta_;
    ui::LaunchProgressTracker launch_progress_;
    std::atomic<int> rumble_atomic_{Settings::kRumbleCount - 1};
    std::atomic<int> trigger_sensitivity_atomic_{0};
    std::array<std::atomic<uint16_t>, 4> last_pad_buttons_{};
    std::atomic<uint16_t> last_pad_pressed_buttons_{0};
    std::atomic<int> last_pad_pressed_slot_{-1};
    std::atomic<bool> last_pad_activity_{false};
    std::string last_pad_test_label_;
    int64_t last_pad_test_ms_ = 0;
    application::InputCoopNotice active_coop_notice_ = application::InputCoopNotice::None;
    std::atomic<bool> cancel_{false}, quit_{false}, after_cancel_{false}, rejected_{false};
    bool drew_transparent_ = false;
    bool drew_external_display_ = false;
    uint32_t drawn_ext_pointer_revision_ = 0;
    int drew_idle_ = 0;
    application::StreamHudSampler hud_sampler_;
    application::StreamHudHistory hud_history_;
    int64_t last_hud_draw_ms_ = 0;
    int drawn_hud_mode_ = 0;
    bool region_refresh_pending_ = false;
    bool cloud_unavailable_notice_shown_ = false;
    std::chrono::steady_clock::time_point last_stats_{};
    int64_t last_refresh_ms_ = 0;
    Settings settings_;
    ArtService art_;
    std::unordered_map<std::string, SDL_Texture *> art_tex_;
    std::list<std::string> art_order_;
    ui::MotionState motion_;
    SDL_Texture *prev_hero_tex_ = nullptr;
    SDL_Texture *cur_hero_tex_ = nullptr;
    std::thread art_decode_thread_;
    std::atomic<bool> art_decode_thread_done_{true};
    std::mutex art_decode_mutex_;
    std::condition_variable art_decode_cv_;
    std::deque<ImageResult> art_decode_in_;
    std::deque<DecodedArt> art_decode_out_;
    bool art_decode_stop_ = true;
    std::atomic<bool> art_req_dirty_{false};
    uint64_t art_visible_hash_ = 0;
    bool art_hash_valid_ = false;
    bool pip_live_ = false;
    bool pip_paused_ = false;
    int settings_focus_ = 0;
    application::RemotePad remote_pad_;
    uint16_t pad_buttons_ = 0;
    bool menu_open_ = false;
    std::atomic<bool> menu_open_atomic_{false};
    // 32-bit atomics only: Tizen 5.5 V8 6.9 forbids WASM i64.atomic.* opcodes.
    std::atomic<uint32_t> stream_non_menu_present_seq_{0};
    std::atomic<uint32_t> stream_menu_closed_at_seq_{0};
    std::atomic<bool> stream_overlay_dirty_{false};
    int menu_focus_ = 0;
    bool drew_stream_menu_ = false;
    int drawn_menu_focus_ = -1;
    bool drawn_menu_coop_ = false, drawn_menu_coop_pending_ = false;
    int drawn_menu_hud_mode_ = -1;
    std::string drawn_menu_title_;
    bool drawn_menu_cloud_ = true;
    int drawn_menu_confirm_ = 0, drawn_menu_confirm_focus_ = 0;
    int drawn_menu_tab_ = 0;
    int drawn_menu_social_scroll_ = 0;
    int drawn_menu_remaining_s_ = 0;
    size_t drawn_menu_ach_count_ = 0;
    size_t drawn_menu_friends_count_ = 0;
    bool drawn_menu_ach_loading_ = false;
    bool drawn_menu_ach_unavail_ = false;
    bool drawn_menu_friends_loading_ = false;
    bool drawn_menu_friends_unavail_ = false;
    bool drawn_menu_tab_bar_focused_ = false;
    int stream_menu_tab_ = screens::guide_tab::kPrimary;
    screens::SocialListView stream_social_view_;
    int stream_remaining_playtime_s_ = 0;
    std::string stream_game_id_;
    enum class SocialJobKind { Achievements, Friends, Playtime, OwnPresence };
    struct SocialJob {
        SocialJobKind kind = SocialJobKind::Achievements;
        uint32_t epoch = 0;
        std::string title_id;
        std::string game_id;
    };
    std::thread social_thread_;
    std::atomic<bool> social_thread_done_{true};
    std::mutex social_mutex_;
    std::condition_variable social_cv_;
    std::condition_variable social_idle_cv_;
    std::deque<SocialJob> social_jobs_;
    bool social_stop_ = false;
    bool social_job_active_ = false;
    std::atomic<bool> social_job_running_{false};
    std::atomic<bool> social_cancel_{false};
    std::atomic<uint32_t> social_epoch_{0};
    int64_t achievements_fetched_ms_ = 0;
    int64_t friends_fetched_ms_ = 0;
    bool own_presence_loading_ = false;
    int64_t own_presence_fetched_ms_ = 0;
    std::unordered_map<std::string, int> playtime_minutes_cache_;
    std::set<std::string> playtime_attempted_;
    uint32_t pointer_revision_ = 0;
    uint32_t drawn_menu_pointer_revision_ = 0;
    // Separate gameplay and shell input paths: neither shares a mutex with the other.
    ControllerInputRouter game_input_;
    ControllerInputRouter shell_input_;
    std::atomic<bool> shell_captured_{true};
    std::atomic<bool> gameplay_input_active_{false};
    // Runtime boundary: game/session events wake the shell; the shell blocks otherwise.
    std::atomic<uint32_t> shell_events_{0};
    std::atomic<bool> streaming_screen_{false};
    std::atomic<Stream *> stream_live_{nullptr};
    std::atomic<bool> stream_dirty_{false};
    std::atomic<bool> video_frame_dirty_{false};
    std::mutex input_mode_mutex_;
    application::GuideHoldDetector guide_hold_;
    std::array<application::GuideChordDetector, 4> guide_chord_;
    std::mutex guide_mutex_;
    std::condition_variable guide_cv_;
    std::thread guide_thread_;
    std::atomic<bool> guide_thread_done_{true};
    bool guide_stop_ = false;
    std::atomic<int> layout_atomic_{0};
    bool cloudgame_on_ = false;
    std::function<void()> boot_chime_prepare_;
    std::function<bool()> boot_chime_try_play_;
    std::function<void()> boot_chime_stop_;
    std::function<void()> render_reset_hook_;
    std::function<void(SDL_Renderer *)> stream_overlay_hook_;
    std::function<void(bool)> streaming_change_cb_;
    std::function<bool(const SDL_Event &)> event_filter_hook_;
    ui::BootIntroGate boot_intro_;
    bool boot_chime_started_ = false;
    bool boot_chime_failed_ = false;
    std::atomic<bool> boot_intro_skip_requested_{false};
    Screen boot_pending_screen_ = Screen::Busy;
    std::string last_diag_screen_;
    std::function<void(diagnostics::DiagnosticImage, std::string)> pending_ui_screenshot_;
};

}  // namespace xs::tv::app_detail
