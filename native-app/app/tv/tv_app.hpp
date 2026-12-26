// Shared platform-agnostic TV shell App interface and supporting state.
#pragma once

#include <pthread.h>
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
#include <utility>
#include <sstream>
#include <string>
#include <thread>
#include <SDL2/SDL.h>
#include "adapters/diagnostics/local/diagnostics_local.hpp"
#include "adapters/diagnostics/local/diagnostics_protocol.hpp"
#include "adapters/input/virtual/virtual_input.hpp"
#include "adapters/ui/sdl/artwork.hpp"
#include "adapters/ui/sdl/boot_intro.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/launch_guards.hpp"
#include "adapters/ui/sdl/motion.hpp"
#include "adapters/ui/sdl/screens.hpp"
#include "adapters/ui/sdl/ui.hpp"
#include "adapters/transport/webrtc/audio_decoder.hpp"
#include "adapters/transport/webrtc/stream.hpp"
#include "adapters/transport/webrtc/stream_session_adapter.hpp"
#include "adapters/protocol/xbox/artwork_client.hpp"
#include "adapters/protocol/xbox/auth.hpp"
#include "adapters/protocol/xbox/catalog.hpp"
#include "adapters/protocol/xbox/http.hpp"
#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/protocol/update/update_client.hpp"
#include "adapters/input/controller/controller_input_router.hpp"
#include "adapters/storage/file/file_storage.hpp"
#include "adapters/storage/file/settings_store.hpp"
#include "core/application/art_lookahead.hpp"
#include "core/application/background_policy.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/connected_controllers.hpp"
#include "core/application/frame_policy.hpp"
#include "core/application/runtime_events.hpp"
#include "core/application/hud_format.hpp"
#include "core/application/navigation.hpp"
#include "core/application/preview_identity.hpp"
#include "core/application/remote_pad.hpp"
#include "core/application/session_use_case.hpp"
#include "core/application/shell_focus.hpp"
#include "core/application/social_enrichment.hpp"
#include "core/application/stream_profile.hpp"
#include "core/application/settings.hpp"
#include "core/application/sign_in_use_case.hpp"
#include "core/application/startup_cache.hpp"
#include "core/application/toast.hpp"
#include "core/application/ui_automation.hpp"
#include "core/application/update_check.hpp"
#include "core/domain/input.hpp"
#include "core/ports/artwork_port.hpp"
#include "core/ports/auth_port.hpp"
#include "core/ports/clock_port.hpp"
#include "core/ports/console_control_port.hpp"
#include "core/ports/diagnostics_port.hpp"
#include "core/ports/http_port.hpp"
#include "core/ports/media_ports.hpp"
#include "core/ports/platform_port.hpp"
#include "core/ports/social_port.hpp"
#include "core/ports/storage_port.hpp"
#include "core/ports/update_port.hpp"
#include "core/ports/window_port.hpp"

#include "app/tv/background_write_gate.hpp"
#include "app/tv/tv_app_support.hpp"

namespace xs::tv::app_detail {

// Event-only mailbox from the game/session and input sides to the shell runtime.
namespace shell_event {
using application::ShellEvent;
constexpr uint32_t kSession = application::shell_event_bit(ShellEvent::SessionEvent);
constexpr uint32_t kOpenMenu = application::shell_event_bit(ShellEvent::ShellOpenRequest);
constexpr uint32_t kCoop = application::shell_event_bit(ShellEvent::CoopEvent);
constexpr uint32_t kStreamStarted = application::shell_event_bit(ShellEvent::StreamStarted);
}  // namespace shell_event

class App {

public:
    App(ports::PlatformPort &platform, ports::GamepadBackendPort &gamepads, ports::AuthPort &auth,
        ports::ConsoleControlPort &console_control, application::SignInUseCase &sign_in,
        application::CatalogUseCase &catalog,
        application::SessionUseCase &session_use_case, StreamSessionAdapter &stream_adapter,
        ports::StoragePort &storage, ports::ClockPort &clock, ports::WindowPort &window, ports::HttpPort &http,
        ports::ArtworkPort &artwork, ports::MediaSinkPort &sink, ports::UpdatePort &update_port, ui::Ui &ui,
        diagnostics::LocalDiagnostics *diagnostics, VirtualInputSource *virtual_input,
        std::string platform_release, std::string current_version, ports::SocialPort *social = nullptr);
    ~App();
    enum class Screen { BootIntro, SignIn, Busy, Home, Library, Consoles, GameDetail, Settings, Pair, Streaming, Error };
    static const char *screen_id(Screen s);
    void set_boot_chime_hooks(std::function<void()> prepare, std::function<bool()> try_play,
                              std::function<void()> stop);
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
    void click_hit_target(int hit_id);
    void virtual_stream_action(UiAction action);
    void dispatch_virtual_input(const ports::InputEvent &ev);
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
    void stop_art_decoder();
    void start_gamepads();
    void drain_pad_ui();
    void shutdown();

private:
    bool handle_sdl_event(const SDL_Event &e);
    Screen current();
    void set_screen(Screen s);
    void prepare_boot_chime();
    bool try_play_boot_chime();
    void stop_boot_chime();
    bool finish_boot_intro_locked();
    void set_boot_target_screen_locked(Screen s);
    void run(std::function<void()> job, const std::string &busy_title, bool stop_session = true,
             bool show_log = false, const ui::BusyLaunchMeta *launch_meta = nullptr,
             bool error_show_log = false);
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
    void service_stream_events();
    void service_coop_notice(bool reset = false);
    void service_stream_pad_watch();
    void sync_stream_toasts(bool advance);
    void refresh_stream_wait(application::FrameWaitInputs &in);
    void request_shell_event(uint32_t bits);
    void on_session_wake();
    void note_guide_hold_input();
    void guide_timer_loop();
    void stop_guide_timer();
    void open_stream_menu();
    void start_social_worker_locked();
    void stop_social_worker();
    void maybe_fetch_achievements_locked();
    void maybe_fetch_friends_locked();
    void maybe_fetch_playtime_locked(const Game &game);
    void refresh_social_recency_locked();
    void switch_guide_tab_locked(int tab);
    void switch_stream_menu_tab_locked(int tab);
    const AchievementSummary *find_running_game_achievement_locked() const;
    void sync_accessibility_locked();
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
    int next_setting_group_locked(int from, int dir) const;
    void sync_settings_selection_locked();
    void refresh_shell_locked();
    void normalize_shell_focus_locked();
    void rebuild_home_tiles_locked();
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
    void toggle_library_facet_locked(int facet);
    void clear_library_query_locked();
    bool guide_focus_ok_locked(int f) const;
    void activate_header_locked(int cursor, std::unique_lock<std::mutex> &lock);
    void activate_guide_locked(int f, std::unique_lock<std::mutex> &lock);
    void activate_profile_locked(int row, std::unique_lock<std::mutex> &lock);
    bool shell_animating_locked(Screen s, double t) const;
    void sync_motion_tier_locked();
    int64_t toast_remaining_ms_locked() const;
    void mark_ui_dirty() { ui_dirty_.store(true, std::memory_order_release); }
    void wake_ui();
    void wake_ui_controller();
    bool shell_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    bool shell_header_key_locked(UiAction k, std::unique_lock<std::mutex> &lock);
    void focus_header_from_content_locked(int dir, int from_cursor);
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
    void dispatch_pointer(int hit_id);
    void set_ndl_display_rect(const screens::PipRect &r);
    void set_ndl_fullscreen();
    void enter_pip_browse();
    void resume_session();
    bool try_resume_target(const application::SessionTarget &requested);
    void connect_cloud(const Game &t, bool bypass_preflight = false);
    void connect_console(const Console &c, bool bypass_preflight = false);
    void restart_console(ConsoleId console_id);
    void sync_controller_settings();
    void apply_language();
    void cycle_setting(int dir);
    void cycle_controller_setting(int dir);
    void return_to_settings();
    void open_controllers();
    void open_settings();
    void restore_defaults();
    void apply_cycle_settings_locked(int dir);
    static const char *update_dialog_name(int kind);
    static const char *update_dialog_modal_name(int kind);
    bool toast_visible_locked() const;
    void update_toast_clock();
    void close_update_dialog_locked();
    void apply_update_result_dialog_locked(const application::UpdateCheckResult &result);
    void start_update_check(bool automatic);
    void start_manual_update_check();
    void poll_update_check();
    void poll_browser_launch();
    void maybe_auto_update_check();
    void activate_update_dialog_locked(std::unique_lock<std::mutex> &lock);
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
    void update_hud();
    void mask_pixel_rect(std::vector<uint8_t> &pixels, int w, int h, int lx, int ly, int lw, int lh);
    void capture_pending_ui_screenshot(Screen screen);
    void draw(Screen screen, double t);
    void show_error(const std::string &title, const std::string &msg, const char *ok_label = "Try again",
                    const char *alt_label = nullptr);
    void set_failure_title(const std::string &title);
    void set_busy(const std::string &title, const std::string &detail);
    void finish_worker();
    void stop_stream();
    ports::PlatformPort &platform_;
    ports::GamepadBackendPort &gamepads_;
    ports::AuthPort &auth_;
    ports::ConsoleControlPort &console_control_;
    application::SignInUseCase &sign_in_;
    application::CatalogUseCase &catalog_;
    application::SessionUseCase &session_use_case_;
    StreamSessionAdapter &stream_adapter_;
    ports::StoragePort &storage_;
    ports::ClockPort &clock_;
    ports::WindowPort &window_;
    ports::HttpPort &http_;
    ports::MediaSinkPort &sink_;
    ports::UpdatePort &update_port_;
    ports::SocialPort *social_ = nullptr;
    ui::Ui &ui_;
    diagnostics::LocalDiagnostics *diagnostics_ = nullptr;
    VirtualInputSource *virtual_input_ = nullptr;
    std::string platform_release_;
    std::string current_version_;
    std::thread worker_;
    pthread_t ui_thread_{};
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
    std::atomic<bool> job_finished_{true};
    std::atomic<bool> ui_dirty_{true};
    bool nonblocking_wait_ = false;
    std::atomic<bool> ui_wake_pending_{false};
    std::thread update_thread_;
    std::thread browser_thread_;
    std::atomic<bool> browser_running_{false};
    std::atomic<bool> browser_result_pending_{false};
    bool browser_result_ = false;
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
    std::vector<Console> consoles_;
    screens::PairState pair_state_;
    Screen settings_return_screen_ = Screen::Home;
    Screen pair_return_screen_ = Screen::Home;
    int settings_category_ = 0;
    bool settings_category_focus_ = false;
    int settings_confirm_action_ = 0;
    int settings_dialog_focus_ = 1;
    std::vector<screens::SettingRow> settings_rows_;
    int stream_confirm_ = 0;
    int stream_dialog_focus_ = 1;
    int pointer_x_ = 0, pointer_y_ = 0;
    bool pointer_active_ = false;
    bool cursor_shown_ = true;
    std::chrono::steady_clock::time_point last_pointer_move_{};
    std::chrono::steady_clock::time_point stream_started_{};
    bool drew_stream_hint_ = false;
    std::atomic<bool> last_input_pad_{false};
    std::atomic<bool> last_input_ps_{false};
    std::atomic<uint8_t> physical_pads_mask_{0};
    std::atomic<uint8_t> physical_guide_mask_{0};
    std::vector<std::string> hud_lines_, drawn_hud_lines_, drawn_log_lines_, drawn_toast_lines_;
    bool drew_hud_ = false, drew_log_ = false;
    std::chrono::steady_clock::time_point last_hud_{}, last_logs_{};
    uint64_t hud_prev_frames_ = 0, hud_prev_bytes_ = 0;
    // Shell-visible stream overlay state, cached on the main thread between events.
    std::vector<std::string> stream_toast_lines_;
    int64_t stream_toast_deadline_ms_ = -1;
    int stream_idle_kick_ = 0;
    int64_t last_shell_housekeeping_ms_ = 0;
    uint64_t stream_shell_ticks_ = 0;
    uint64_t stream_shell_draws_ = 0;
    uint64_t stream_session_checks_ = 0;
    bool stream_kind_cloud_ = true;
    ConsoleId stream_console_id_;
    std::atomic<int> stream_width_{1280}, stream_height_{720};
    bool session_overlay_ = false;
    bool app_backgrounded_ = false;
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
    std::atomic<int> rumble_atomic_{1};
    std::atomic<uint16_t> last_pad_buttons_{0};
    std::atomic<uint16_t> last_pad_pressed_buttons_{0};
    std::atomic<bool> last_pad_activity_{false};
    std::string last_pad_test_label_;
    int64_t last_pad_test_ms_ = 0;
    application::InputCoopNotice active_coop_notice_ = application::InputCoopNotice::None;
    std::atomic<bool> cancel_{false}, quit_{false}, after_cancel_{false}, rejected_{false};
    bool drew_transparent_ = false;
    int drew_idle_ = 0;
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
    int menu_focus_ = 0;
    bool drew_stream_menu_ = false;
    int drawn_menu_focus_ = -1;
    bool drawn_menu_hud_ = false, drawn_menu_logs_ = false;
    bool drawn_menu_coop_ = false, drawn_menu_coop_pending_ = false;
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
    enum class SocialJobKind { Achievements, Friends, Playtime };
    struct SocialJob {
        SocialJobKind kind = SocialJobKind::Achievements;
        uint32_t epoch = 0;
        std::string title_id;
        std::string game_id;
    };
    std::thread social_thread_;
    std::mutex social_mutex_;
    std::condition_variable social_cv_;
    std::deque<SocialJob> social_jobs_;
    bool social_stop_ = false;
    std::atomic<bool> social_cancel_{false};
    std::atomic<uint32_t> social_epoch_{0};
    int64_t achievements_fetched_ms_ = 0;
    int64_t friends_fetched_ms_ = 0;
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
    std::mutex input_mode_mutex_;
    application::GuideHoldDetector guide_hold_;
    std::mutex guide_mutex_;
    std::condition_variable guide_cv_;
    std::thread guide_thread_;
    bool guide_stop_ = false;
    std::atomic<int> layout_atomic_{0};
    bool cloudgame_on_ = false;
    std::function<void()> boot_chime_prepare_;
    std::function<bool()> boot_chime_try_play_;
    std::function<void()> boot_chime_stop_;
    ui::BootIntroGate boot_intro_;
    bool boot_chime_started_ = false;
    bool boot_chime_failed_ = false;
    std::atomic<bool> boot_intro_skip_requested_{false};
    Screen boot_pending_screen_ = Screen::Busy;
    std::string last_diag_screen_;
    std::function<void(diagnostics::DiagnosticImage, std::string)> pending_ui_screenshot_;
};

}  // namespace xs::tv::app_detail
