#include "tv_app.hpp"

#include "application/frame_policy.hpp"

namespace xs::tv::app_detail {
namespace {


constexpr int64_t kShellHousekeepingMs = 100;
constexpr auto kStreamStartHint = std::chrono::seconds(6);


int64_t steady_now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t remaining_ms(std::chrono::steady_clock::time_point due,
                     std::chrono::steady_clock::time_point now) {
    if (now >= due) return 0;
    const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(due - now).count();
    return std::max<int64_t>(1, (us + 999) / 1000);
}

}  // namespace

App::App(ports::PlatformPort &platform, ports::GamepadBackendPort &gamepads, ports::AuthPort &auth,
         ports::ConsoleControlPort &console_control, application::SignInUseCase &sign_in,
         application::CatalogUseCase &catalog, application::SessionUseCase &session_use_case,
         StreamSessionAdapter &stream_adapter, ports::StoragePort &storage,
         storage::ScopedStoragePort &account_storage, ports::ClockPort &clock,
         ports::WindowPort &window, ports::HttpPort &http, ports::ArtworkPort &artwork, ports::MediaSinkPort &sink,
         ports::UpdatePort &update_port, ui::Ui &ui, diagnostics::LocalDiagnostics *diagnostics,
         VirtualInputSource *virtual_input, std::string platform_release, std::string current_version,
         ports::SocialPort *social, ports::CompanionPort *companion, ports::GoogleCastPort *google_cast)
        : platform_(platform), gamepads_(gamepads), auth_(auth), console_control_(console_control),
          sign_in_(sign_in), catalog_(catalog),
          session_use_case_(session_use_case),
          stream_adapter_(stream_adapter), storage_(storage), account_storage_(account_storage),
          clock_(clock), window_(window), http_(http),
          sink_(sink), update_port_(update_port), social_(social), companion_(companion),
          google_cast_(google_cast), ui_(ui),
          diagnostics_(diagnostics), virtual_input_(virtual_input),
          platform_release_(std::move(platform_release)),
          current_version_(std::move(current_version)),
          art_(artwork,
#if defined(__EMSCRIPTEN__)
               "/tmp/art-cache/titles.json", 8u * 1024u * 1024u
#else
               storage_.cache_path("titles.json"),
               platform_.capabilities().modern_decoder ? 48u * 1024u * 1024u : 20u * 1024u * 1024u
#endif
          ) {
    ui_thread_ = pthread_self();
    ui_thread_id_ = std::this_thread::get_id();

    // Prewarm the four face-button glyph textures outside the first controller input frame.
    ui_.glyph(ui::Glyph::Cross, 0, 0, 1, ui::Color{0, 0, 0, 0});
    ui_.glyph(ui::Glyph::Circle, 0, 0, 1, ui::Color{0, 0, 0, 0});
    ui_.glyph(ui::Glyph::Square, 0, 0, 1, ui::Color{0, 0, 0, 0});
    ui_.glyph(ui::Glyph::Triangle, 0, 0, 1, ui::Color{0, 0, 0, 0});
    sink_.set_wake_callback([this] { on_session_wake(); });
    if (diagnostics_) diagnostics_->set_wake_callback([this] { wake_ui(); });
    guide_thread_done_.store(false, std::memory_order_release);
    guide_thread_ = std::thread([this] { guide_timer_loop(); });
    settings_.load(storage_);
    library_.sort = clamp_library_sort(settings_.library_sort);
    {
        storage::AccountRosterStore roster_store(storage_);
        roster_ = roster_store.load();
        if (!roster_.active_id.empty()) {
            account_storage_.set_account_id(roster_.active_id);
        }
        sync_shell_accounts_locked();
#if !defined(XC_PREVIEW_BUILD) || !XC_PREVIEW_BUILD
        if (diagnostics_) {
            std::vector<std::string> terms;
            for (const auto &acct : roster_.accounts) {
                if (!acct.gamertag.empty()) terms.push_back(acct.gamertag);
                if (!acct.display_name.empty()) terms.push_back(acct.display_name);
            }
            if (!terms.empty()) diagnostics_->add_private_terms(terms);
        }
#endif
    }
    load_favorites_locked();
    auth_.set_preferred_region(settings_.region);
    auth_.set_region_bypass(settings_.region_bypass);
    sink_.set_aspect_ratio(settings_.aspect_ratio);
    last_refresh_ms_ = clock_.monotonic_ms();
    sync_controller_settings();
    sync_motion_tier_locked();
    sync_accessibility_locked();
    apply_language();
    refresh_settings_rows();
    init_companion();
    init_google_cast();
    stream_adapter_.set_stream_observer([this](Stream *stream) { on_stream_created(stream); });
    art_.start();
    art_decode_stop_ = false;
    art_decode_thread_done_.store(false, std::memory_order_release);
    art_decode_thread_ = std::thread([this] { art_decode_loop(); });
}

App::~App() {
    shutdown();
    if (avatar_) SDL_DestroyTexture(avatar_);
    prev_hero_tex_ = nullptr;
    cur_hero_tex_ = nullptr;
    home_.prev_hero_art = nullptr;
    for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
    art_tex_.clear();
    art_.stop();
}
const char *App::screen_id(App::Screen s) {
    switch (s) {
        case Screen::BootIntro: return "boot_intro";
        case Screen::SignIn: return "signin";
        case Screen::Busy: return "busy";
        case Screen::Home: return "home";
        case Screen::Library: return "library";
        case Screen::Consoles: return "consoles";
        case Screen::GameDetail: return "game_detail";
        case Screen::Settings: return "settings";
        case Screen::Pair: return "pair";
        case Screen::Streaming: return "streaming";
        case Screen::CompanionController: return "companion_controller";
        case Screen::GoogleCastController: return "google_cast_controller";
        case Screen::Error: return "error";
    }
    return "unknown";
}

void App::wake_ui() {
    mark_ui_dirty();
    bool expected = false;
    if (!ui_wake_pending_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
    SDL_Event wake{};
    wake.type = SDL_USEREVENT;
    if (SDL_PushEvent(&wake) <= 0) ui_wake_pending_.store(false, std::memory_order_release);
}

void App::wake_ui_controller() { wake_ui(); }

void App::request_shell_event(uint32_t bits) {
    shell_events_.fetch_or(bits, std::memory_order_acq_rel);
    wake_ui();
}

void App::on_session_wake() { request_shell_event(shell_event::kSession); }

void App::note_guide_hold_input() {
    const uint8_t guide_mask = physical_guide_mask_.load(std::memory_order_acquire);
    const uint8_t chord_mask = physical_chord_mask_.load(std::memory_order_acquire);
    const bool gameplay = gameplay_input_active_.load(std::memory_order_acquire);
    const int64_t now = steady_now_ms();
    bool triggered = false;
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        if (guide_stop_) return;
        if (guide_hold_.update(guide_mask, now)) triggered = true;
        for (int i = 0; i < 4; ++i) {
            const bool held = gameplay && ((chord_mask & (1u << i)) != 0);
            if (guide_chord_[static_cast<size_t>(i)].update(held, held, now)) triggered = true;
        }
    }
    guide_cv_.notify_all();
    if (triggered && gameplay_input_active_.load(std::memory_order_acquire)) {
        shell_events_.fetch_or(shell_event::kOpenMenu, std::memory_order_acq_rel);
        wake_ui();
    }
}

void App::reset_guide_detectors() {
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        guide_hold_.reset();
        for (auto &chord : guide_chord_) chord.reset();
    }
    guide_cv_.notify_all();
}

void App::guide_timer_loop() {
    ThreadDoneGuard done{guide_thread_done_};
    std::unique_lock<std::mutex> lock(guide_mutex_);
    auto next_deadline = [&]() -> int64_t {
        int64_t best = guide_hold_.next_deadline_ms();
        for (const auto &chord : guide_chord_) {
            const int64_t due = chord.next_deadline_ms();
            if (due >= 0 && (best < 0 || due < best)) best = due;
        }
        return best;
    };
    for (;;) {
        if (guide_stop_) break;
        const int64_t due = next_deadline();
        if (due < 0) {
            guide_cv_.wait(lock, [this, &next_deadline] {
                return guide_stop_ || next_deadline() >= 0;
            });
            continue;
        }
        const int64_t now = steady_now_ms();
        if (now < due) {
            guide_cv_.wait_for(lock, std::chrono::milliseconds(due - now));
            continue;
        }
        const uint8_t guide_mask = physical_guide_mask_.load(std::memory_order_acquire);
        const uint8_t chord_mask = physical_chord_mask_.load(std::memory_order_acquire);
        const bool gameplay = gameplay_input_active_.load(std::memory_order_acquire);
        bool triggered = guide_hold_.update(guide_mask, now);
        for (int i = 0; i < 4; ++i) {
            const bool held = gameplay && ((chord_mask & (1u << i)) != 0);
            if (guide_chord_[static_cast<size_t>(i)].update(held, held, now)) triggered = true;
        }
        lock.unlock();
        if (triggered && gameplay_input_active_.load(std::memory_order_acquire)) {
            shell_events_.fetch_or(shell_event::kOpenMenu, std::memory_order_acq_rel);
            wake_ui();
        }
        lock.lock();
    }
}

bool App::stop_guide_timer() {
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        guide_stop_ = true;
    }
    guide_cv_.notify_all();
    return join_or_detach_thread(guide_thread_, nonblocking_wait_,
                                 guide_thread_done_.load(std::memory_order_acquire));
}

void App::set_menu_open(bool open) {
    if (menu_open_ && !open) {
        stream_menu_closed_at_seq_.store(
            stream_non_menu_present_seq_.load(std::memory_order_acquire),
            std::memory_order_release);
    }
    menu_open_ = open;
    menu_open_atomic_.store(open, std::memory_order_release);
}

void App::open_stream_menu() {
    {
        std::lock_guard<std::mutex> lock(m_);
        release_pad_locked();
        set_menu_open(true);
        drew_stream_menu_ = false;
        menu_focus_ = 0;
        stream_menu_tab_ = screens::guide_tab::kPrimary;
        stream_social_view_.scroll = 0;
        stream_social_view_.tab_bar_focused = false;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        const int live_rem = stream_adapter_.remaining_playtime_seconds();
        if (live_rem > 0) stream_remaining_playtime_s_ = live_rem;
        refresh_input_live_locked();
    }
    reset_guide_detectors();
    mark_stream_dirty();
    mark_ui_dirty();
    LOGI("input", "Stream menu opened");
}

void App::open_stream_menu_end_confirm() {
    open_stream_menu();
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_confirm_ = 1;
        stream_dialog_focus_ = 1;
    }
    mark_stream_dirty();
    mark_ui_dirty();
}

void App::set_boot_chime_hooks(std::function<void()> prepare, std::function<bool()> try_play,
                               std::function<void()> stop) {
    boot_chime_prepare_ = std::move(prepare);
    boot_chime_try_play_ = std::move(try_play);
    boot_chime_stop_ = std::move(stop);
}

void App::set_render_reset_hook(std::function<void()> hook) { render_reset_hook_ = std::move(hook); }

void App::set_stream_overlay_hook(std::function<void(SDL_Renderer *)> hook) {
    stream_overlay_hook_ = std::move(hook);
}

void App::set_companion_controller_change_callback(std::function<void(bool)> cb) {
    companion_controller_change_cb_ = std::move(cb);
}

void App::set_google_cast_controller_change_callback(std::function<void(bool)> cb) {
    google_cast_controller_change_cb_ = std::move(cb);
}

void App::request_stream_overlay_redraw() {
    stream_overlay_dirty_.store(true, std::memory_order_release);
    mark_stream_dirty();
    wake_ui();
}

void App::clamp_portable_scroll_offsets_locked() {
    const ui::LayoutMode mode = ui_.layout_mode();
    if (!ui::supports_touch_drag_scroll(mode)) {
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
        settings_scroll_px_ = 0;
        settings_touch_scroll_active_ = false;
        consoles_view_.scroll_px = 0;
        consoles_view_.touch_scroll_active = false;
        detail_.scroll_px = 0;
        return;
    }
    if (!library_.titles.empty() && !library_.keyboard_open) {
        const auto layout = library_grid_layout_locked();
        const int eff_px = layout.effective_portable_scroll_px(
            false, library_.touch_scroll_active, library_.scroll_px, library_.scroll_row,
            library_.focus, library_.saved_focus);
        library_.scroll_px = eff_px;
        library_.scroll_row = layout.first_visible_row_px(eff_px);
    } else {
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
    }
    if (!settings_rows_.empty()) {
        const auto sm =
            screens::settings_scroll_metrics(ui_, settings_rows_, settings_category_, settings_focus_);
        settings_scroll_px_ = ui::clamp_scroll_px(settings_scroll_px_, sm.max_scroll_px, mode);
        if (sm.max_scroll_px <= 0) settings_touch_scroll_active_ = false;
    } else {
        settings_scroll_px_ = 0;
        settings_touch_scroll_active_ = false;
    }
    if (!consoles_.empty()) {
        const auto cm = screens::consoles_scroll_metrics(ui_, static_cast<int>(consoles_.size()));
        if (cm.responsive) {
            const int eff_px = ui::effective_consoles_portable_scroll_px(
                true, consoles_view_.touch_scroll_active, consoles_view_.scroll_px,
                consoles_view_.scroll_row, consoles_view_.focus, consoles_view_.saved_focus,
                shell_.header_focused, static_cast<int>(consoles_.size()), cm.cols,
                screens::consoles_responsive_visible_rows(ui_), cm.pitch, cm.max_scroll_px,
                application::kConsolesFocusRefresh);
            consoles_view_.scroll_px = eff_px;
            consoles_view_.scroll_row = cm.pitch > 0 ? (eff_px / cm.pitch) : 0;
        } else {
            consoles_view_.scroll_px = 0;
            consoles_view_.touch_scroll_active = false;
        }
    } else {
        consoles_view_.scroll_px = 0;
        consoles_view_.touch_scroll_active = false;
    }
    const auto dm = screens::detail_scroll_metrics(ui_, detail_);
    detail_.scroll_px = dm.scrollable ? ui::clamp_scroll_px(detail_.scroll_px, dm.max_scroll_px, mode) : 0;
}

void App::on_viewport_changed() {
    ui_.refresh_render_state();
    ui::ViewportVideoResyncMode resync_mode = ui::ViewportVideoResyncMode::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        clamp_portable_scroll_offsets_locked();
        resync_mode = ui::resolve_viewport_video_resync(ui_.form_factor(), stream_ != nullptr,
                                                        session_overlay_, pip_live_, pip_paused_);
    }
    if (resync_mode == ui::ViewportVideoResyncMode::PipRect) {
        const screens::PipRect r = screens::pip_rect(ui_);
        set_ndl_display_rect(r);
    } else if (resync_mode == ui::ViewportVideoResyncMode::Fullscreen) {
        set_ndl_fullscreen();
    }
    drew_transparent_ = false;
    drew_stream_menu_ = false;
    drawn_pad_lost_ = false;
    drew_idle_ = 0;
    mark_ui_dirty();
    mark_stream_dirty();
}

void App::handle_render_device_reset() {
    ui_.clear_caches();
    ui_.refresh_render_state();
    {
        std::lock_guard<std::mutex> lock(m_);
        for (auto &[key, tex] : art_tex_) {
            if (tex) SDL_DestroyTexture(tex);
            art_.release_image(key);
        }
        art_tex_.clear();
        art_order_.clear();
        prev_hero_tex_ = nullptr;
        cur_hero_tex_ = nullptr;
        home_.prev_hero_art = nullptr;
        home_.hero_blend = 1.0f;
        auto clear_tile_art = [](screens::TitleTile &t) {
            t.art = nullptr;
            t.hero_art = nullptr;
        };
        for (auto &t : home_.titles) clear_tile_art(t);
        for (auto &t : home_.featured) clear_tile_art(t);
        for (auto &t : library_.titles) clear_tile_art(t);
        clear_tile_art(detail_.tile);
        clear_tile_art(shell_.last_played);
        motion_.art_fades.clear();
        motion_.clear_hero_fade();
        if (avatar_) {
            SDL_DestroyTexture(avatar_);
            avatar_ = nullptr;
        }
        shell_.avatar = nullptr;
        if (!avatar_bytes_.empty()) avatar_dirty_ = true;
        refresh_art_pointers_locked();
        art_req_dirty_.store(true, std::memory_order_release);
        art_hash_valid_ = false;
    }
    drew_stream_menu_ = false;
    drew_transparent_ = false;
    drew_stream_hint_ = false;
    drew_idle_ = 0;
    drawn_hud_mode_ = 0;
    last_hud_draw_ms_ = 0;
    drawn_pad_lost_ = false;
    drawn_toast_lines_.clear();
    if (render_reset_hook_) render_reset_hook_();
    mark_ui_dirty();
    mark_stream_dirty();
    LOGI("ui", "SDL render device reset; texture caches invalidated");
}

void App::prepare_boot_chime() {
    if (boot_chime_prepare_) boot_chime_prepare_();
}

bool App::try_play_boot_chime() {
    if (boot_chime_started_ || boot_chime_failed_) return true;
    if (!boot_chime_try_play_) return true;
    if (!boot_chime_try_play_()) return false;
    boot_chime_started_ = true;
    return true;
}

void App::stop_boot_chime() {
    if (boot_chime_stop_) boot_chime_stop_();
}

void App::set_boot_target_screen_locked(App::Screen s) {
    if (boot_intro_.active) {
        boot_pending_screen_ = s;
        return;
    }
    screen_ = s;
}

bool App::finish_boot_intro_locked() {
    if (!boot_intro_.finish()) return false;
    screen_ = boot_pending_screen_;
    streaming_screen_.store(screen_ == Screen::Streaming, std::memory_order_release);
    normalize_shell_focus_locked();
    mark_ui_dirty();
    return true;
}

bool App::shell_animating_locked(Screen s, double t) const {
    if (s == Screen::Streaming || s == Screen::CompanionController ||
        s == Screen::GoogleCastController)
        return false;
    if (cast_modal_.open && (cast_modal_.scanning || cast_modal_.busy)) return true;
    if (google_cast_modal_.open && (google_cast_modal_.scanning || google_cast_modal_.connecting))
        return true;
    if (s == Screen::BootIntro) return boot_intro_.active;
    if (motion_.active(t)) return true;
    switch (s) {
        case Screen::SignIn:
            // Spinner while requesting/confirming the code; a code + error is fully static.
            return signin_.error.empty() || signin_.code.empty();
        case Screen::Busy:
            return true;
        case Screen::Pair: {
            if (pair_state_.scanning || pair_state_.busy) return true;
            if (!last_pad_test_label_.empty() && last_pad_test_ms_ > 0 &&
                steady_now_ms() - last_pad_test_ms_ < 1700)
                return true;
            return false;
        }
        case Screen::Settings:
            return update_dialog_ == screens::update_dialog::kChecking;
        default:
            return false;
    }
}

void App::sync_motion_tier_locked() {
    ui::MotionTier tier = ui::MotionTier::Full;
    if (settings_.ui_animations == 1) tier = ui::MotionTier::Full;
    else if (settings_.ui_animations == 2) tier = ui::MotionTier::Reduced;
    else if (settings_.ui_animations == 3) tier = ui::MotionTier::Minimal;
    else tier = platform_.capabilities().supports_fluid_motion ? ui::MotionTier::Full
                                                               : ui::MotionTier::Reduced;
    motion_.set_tier(tier);
    if (tier != ui::MotionTier::Full) {
        prev_hero_tex_ = nullptr;
        home_.prev_hero_art = nullptr;
        home_.hero_blend = 1.0f;
    }
}

int64_t App::toast_remaining_ms_locked() const {
    if (!toast_visible_locked() || toasts_.empty()) return -1;
    int64_t remaining = toasts_.entries().front().remaining_ms;
    for (const auto &entry : toasts_.entries()) remaining = std::min(remaining, entry.remaining_ms);
    return std::max<int64_t>(0, remaining);
}

// Sign in if needed, then load the profile and consoles and show the start screen.
void App::load_home() {
    bool prepare_chime = false;
    // Signed-out startup shows the sign-in screen itself; a retry from Error needs a visible busy state.
    const bool retry_from_error = current() == Screen::Error;
    {
        std::lock_guard<std::mutex> lock(m_);
        err_focus_ = 0;
        if (sign_in_.has_session()) {
            err_alt_label_ = "Sign out";
            on_error_alt_ = [this] { sign_out(); };
        } else {
            err_alt_label_.clear();
            on_error_alt_ = nullptr;
        }
        if (boot_intro_.arm(true)) {
            boot_chime_started_ = false;
            boot_chime_failed_ = false;
            boot_intro_skip_requested_.store(false, std::memory_order_release);
            boot_pending_screen_ = sign_in_.has_session() ? Screen::Busy : Screen::SignIn;
            screen_ = Screen::BootIntro;
            prepare_chime = (settings_.startup_sound != 0);
        }
    }
    if (prepare_chime) prepare_boot_chime();
    run([this] { job_home(); },
        sign_in_.has_session() ? "Loading your profile" : (retry_from_error ? "Connecting..." : ""));
    on_error_ok_ = [this] { load_home(); };
    on_error_back_ = [this] { quit_ = true; };
}

// Dev-bridge panic/stop: drop virtual input, cancel a busy job, or end a live session safely.
void App::panic() {
    release_pad();
    if (current() == Screen::Busy) {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
        busy_title_ = "Cancelling\xE2\x80\xA6";
        busy_detail_.clear();
        after_cancel_ = true;
    } else if (stream_) {
        stop_stream();
        set_screen(Screen::Home);
        request_refresh();
        last_stats_ = std::chrono::steady_clock::now();
    }
    if (diagnostics_) diagnostics_->record_event({"marker", "panic", "released input and stopped active session"});
    LOGW("main", "Diagnostics panic: automation stopped");
    wake_ui();
}

// One pass of the main loop: input, event-driven game/session servicing, shell drawing.
// False when the app should exit.
void App::set_nonblocking_wait(bool enabled) {
    nonblocking_wait_ = enabled;
    worker_.set_nonblocking(enabled);
}

bool App::tick(double t) {
    if (quit_) return !drain_before_exit();
    gamepads_.poll();
    if (diagnostics_) diagnostics_->poll();
    const bool streaming_at_top = streaming_screen_.load(std::memory_order_acquire);
    if (streaming_at_top) stream_shell_ticks_++;
    if (streaming_at_top != cloudgame_on_) {
        window_.set_gamepad_exclusive(streaming_at_top);
        cloudgame_on_ = streaming_at_top;
    }
    const auto wait_started = std::chrono::steady_clock::now();
    application::FrameWaitInputs wait_inputs;
    if (streaming_at_top) {
        refresh_stream_wait(wait_inputs);
    } else {
        wait_inputs.backgrounded = app_backgrounded_;
        wait_inputs.dirty = ui_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
                            rejected_.load() || (after_cancel_.load() && worker_.finished());
        wait_inputs.controller_present = physical_pads_mask_.load(std::memory_order_acquire) != 0;
        wait_inputs.pending_input = shell_input_.has_ui_actions() ||
                                    (virtual_input_ && virtual_input_->pending() != 0);
        wait_inputs.release_remaining_ms =
            remote_pad_.pending() ? remote_pad_.release_remaining_ms(steady_now_us()) : -1;
        {
            std::lock_guard<std::mutex> lock(m_);
            wait_inputs.session_overlay = screen_ != Screen::Streaming && session_overlay_ && stream_ != nullptr;
            wait_inputs.animating = shell_animating_locked(screen_, t);
            wait_inputs.toast_remaining_ms = toast_remaining_ms_locked();
        }
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            if (!art_decode_out_.empty()) wait_inputs.animating = true;
        }
    }
    const int wait_ms = nonblocking_wait_ ? 0 : application::frame_wait_ms(wait_inputs);
    const bool toast_due = wait_inputs.toast_remaining_ms >= 0 && wait_inputs.toast_remaining_ms <= 1;
    SDL_Event e;
    const int wait_result = SDL_WaitEventTimeout(&e, wait_ms);
    t += std::chrono::duration<double>(std::chrono::steady_clock::now() - wait_started).count();
    // Reap deferred transitions before dispatching new input so superseded pending actions
    // can never fire after newer user input has already started another worker.
    reap_finished_threads();
    if (wait_result > 0 && !handle_sdl_event(e)) quit_ = true;
    while (SDL_PollEvent(&e))
        if (!handle_sdl_event(e)) quit_ = true;
    ui_wake_pending_.store(false, std::memory_order_release);
    if (quit_) return !drain_before_exit();
    poll_signin_browser_launch();
    poll_browser_launch();
    if (app_backgrounded_) {
        bool finished_boot = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
            if (boot_intro_.long_background_expired(cur_s)) finished_boot = finish_boot_intro_locked();
        }
        if (finished_boot) stop_boot_chime();
        return true;
    }
    if (virtual_input_ && virtual_input_->pending() != 0) {
        std::vector<ports::InputEvent> events = virtual_input_->poll();
        for (const auto &ev : events) dispatch_virtual_input(ev);
        if (quit_) return !drain_before_exit();
    }
    const bool keep_running = application::service_frame_turn(
        [this] { return quit_.load(std::memory_order_acquire); },
        [this] {
            if (shell_input_.has_ui_actions()) drain_pad_ui();
        },
        [this, t, toast_due] {
            if (streaming_screen_.load(std::memory_order_acquire)) return process_streaming_frame(t);
            return process_shell_frame(t, toast_due);
        });
    if (keep_running) return true;
    return !drain_before_exit();
}

// Stream wait inputs are lock-free on the main thread: while pure gameplay is dormant the
// shell sleeps until an input/session event or a real release/overlay deadline.
void App::refresh_stream_wait(application::FrameWaitInputs &in) {
    in.backgrounded = app_backgrounded_;
    in.streaming = true;
    in.shell_active = stream_shell_active();
    in.stream_menu_open = menu_open_;
    in.controller_present = physical_pads_mask_.load(std::memory_order_acquire) != 0;
    in.pending_input = shell_input_.has_ui_actions() ||
                       (virtual_input_ && virtual_input_->pending() != 0);
    const bool pad_lost = stream_pad_lost_overlay_.load(std::memory_order_acquire);
    const bool needs_transparent_clear = application::stream_shell_needs_transparent_clear(
        menu_open_ || pad_lost, stream_idle_kick_ > 0, drew_transparent_);
    in.dirty = in.shell_active && (stream_dirty_.load(std::memory_order_acquire) ||
                                   stream_overlay_dirty_.load(std::memory_order_acquire) ||
                                   pending_ui_screenshot_ != nullptr ||
                                   shell_events_.load(std::memory_order_acquire) != 0 ||
                                   rejected_.load() || (after_cancel_.load() && worker_.finished()) ||
                                   (pad_lost != drawn_pad_lost_) || needs_transparent_clear);
    in.release_remaining_ms =
        remote_pad_.pending() ? remote_pad_.release_remaining_ms(steady_now_us()) : -1;
    if (cast_modal_animating_atomic_.load(std::memory_order_acquire) ||
        google_cast_modal_animating_atomic_.load(std::memory_order_acquire)) {
        in.overlay_anim_remaining_ms = application::kFrameWaitAnimatedMs;
    }
    if (!menu_open_ && in.shell_active) {
        if (!pad_lost) {
            const auto now = std::chrono::steady_clock::now();
            int64_t hint_remaining = -1;
            const bool active_hint = !platform_.external_display_active() &&
                !stream_hint_suppressed() &&
                stream_started_.time_since_epoch().count() != 0 && now - stream_started_ < kStreamStartHint;
            if (active_hint) {
                hint_remaining = remaining_ms(stream_started_ + kStreamStartHint, now);
            } else if (drew_stream_hint_) {
                hint_remaining = 0;
            }
            in.stream_hint_remaining_ms = hint_remaining;
        }
        if (stream_idle_kick_ > 0) in.idle_warning_remaining_ms = application::kFrameWaitStreamMs;
        if (stream_toast_deadline_ms_ >= 0) {
            const int64_t remaining = stream_toast_deadline_ms_ - steady_now_ms();
            in.toast_remaining_ms = remaining > 0 ? remaining : 0;
        }
        const bool hud_visible = settings_.hud > 0 && !pad_lost && stream_idle_kick_ <= 0 &&
                                 stream_confirm_ == 0;
        if (hud_visible) {
            in.hud_remaining_ms =
                application::hud_next_deadline_ms(true, steady_now_ms(), last_hud_draw_ms_);
        } else if (drawn_hud_mode_ > 0 && !pad_lost && stream_idle_kick_ <= 0) {
            in.dirty = true;
        }
    }
}

bool App::stream_shell_active() const {
    if (!streaming_screen_.load(std::memory_order_acquire)) return true;
    if (stream_live_.load(std::memory_order_acquire) == nullptr) return true;
    application::StreamShellOverlayState state;
    state.shell_events_pending = shell_events_.load(std::memory_order_acquire) != 0;
    state.menu_open = menu_open_ || cast_modal_open_atomic_.load(std::memory_order_acquire);
    state.stream_confirm = stream_confirm_ != 0;
    state.hud = (settings_.hud > 0 && stream_live_.load(std::memory_order_acquire) != nullptr) ||
                drawn_hud_mode_ > 0;
    state.logs = false;
    state.idle_warning = stream_idle_kick_ > 0;
    state.hint_active = drew_stream_hint_;
    state.toasts = !stream_toast_lines_.empty() || !drawn_toast_lines_.empty();
    state.pending_screenshot = pending_ui_screenshot_ != nullptr;
    state.dirty = stream_dirty_.load(std::memory_order_acquire) ||
                  stream_overlay_dirty_.load(std::memory_order_acquire) ||
                  (stream_pad_lost_overlay_.load(std::memory_order_acquire) != drawn_pad_lost_);
    state.drew_transparent = drew_transparent_;
    return application::stream_shell_active(state);
}

bool App::process_streaming_frame(double t) {
    const uint32_t events = shell_events_.exchange(0, std::memory_order_acq_rel);
    if (events & shell_event::kCompanion) {
        service_companion_events();
        if (!streaming_screen_.load(std::memory_order_acquire)) return process_shell_frame(t, false);
    }
    if (events & shell_event::kGoogleCast) {
        service_google_cast_events();
        if (!streaming_screen_.load(std::memory_order_acquire)) return process_shell_frame(t, false);
    }
    if ((events & shell_event::kStreamStarted) && streaming_screen_.load(std::memory_order_acquire))
        ui_.release_cached_layer();
    if ((events & shell_event::kOpenMenu) && !menu_open_ &&
        !cast_modal_open_atomic_.load(std::memory_order_acquire) && stream_live_.load() &&
        gameplay_input_active_.load(std::memory_order_acquire)) {
        open_stream_menu();
    }
    if (events & shell_event::kSession) service_stream_events();
    if (!streaming_screen_.load(std::memory_order_acquire)) return process_shell_frame(t, false);
    if (events & (shell_event::kCoop | shell_event::kStreamStarted)) {
        service_coop_notice((events & shell_event::kStreamStarted) != 0);
        service_stream_pad_watch();
    }
    if (remote_pad_.pending()) flush_releases();
    const int64_t now_ms = steady_now_ms();
    const bool toast_due = stream_toast_deadline_ms_ >= 0 && now_ms >= stream_toast_deadline_ms_;
    // While gameplay is active the session wakes the shell through events only. Poll the idle
    // warning countdown solely while that visible overlay is showing and the menu is closed.
    if (events != 0 || (stream_idle_kick_ > 0 && !menu_open_)) {
        service_stream_events();
        if (!streaming_screen_.load(std::memory_order_acquire)) return process_shell_frame(t, false);
    }
    const bool need_toast_sync =
        events != 0 || stream_dirty_.load(std::memory_order_acquire) || toast_due;
    if (need_toast_sync) sync_stream_toasts(true);
    if (!stream_shell_active()) return true;
    if (menu_open_) {
        const bool dirty = stream_dirty_.exchange(false, std::memory_order_acq_rel) ||
                           pending_ui_screenshot_;
        if (dirty) {
            stream_shell_draws_++;
            draw(Screen::Streaming, t);
        }
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool pad_lost = stream_pad_lost_overlay_.load(std::memory_order_acquire);
    const bool needs_transparent_clear = application::stream_shell_needs_transparent_clear(
        menu_open_ || pad_lost, stream_idle_kick_ > 0, drew_transparent_);
    const int target_hud = (!pad_lost && stream_idle_kick_ <= 0)
                               ? std::clamp(settings_.hud, 0, Settings::kHudModeCount - 1)
                               : 0;
    const bool hud_due =
        (target_hud != drawn_hud_mode_) ||
        (target_hud > 0 && application::hud_next_deadline_ms(true, now_ms, last_hud_draw_ms_) == 0);
    bool due = stream_dirty_.exchange(false, std::memory_order_acq_rel) ||
               stream_overlay_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
               needs_transparent_clear || stream_toast_lines_ != drawn_toast_lines_ ||
               stream_idle_kick_ != drew_idle_ || (pad_lost != drawn_pad_lost_) || hud_due;
    if (!due && !pad_lost) {
        const bool active_hint = !platform_.external_display_active() &&
            !stream_hint_suppressed() &&
            stream_started_.time_since_epoch().count() != 0 && now - stream_started_ < kStreamStartHint;
        if (drew_stream_hint_ != active_hint) due = true;
    }
    if (due) {
        stream_shell_draws_++;
        draw(Screen::Streaming, t);
    }
    return true;
}

bool App::process_shell_frame(double t, bool toast_due) {
    refresh_background_gate();
    const int64_t now_ms = steady_now_ms();
    const uint32_t events = shell_events_.exchange(0, std::memory_order_acq_rel);
    if (events & shell_event::kCompanion) service_companion_events();
    if (events & shell_event::kGoogleCast) service_google_cast_events();
    if ((events & shell_event::kSession) && stream_live_.load()) service_stream_events();
    if ((events & (shell_event::kCoop | shell_event::kStreamStarted)) && stream_live_.load()) {
        service_coop_notice((events & shell_event::kStreamStarted) != 0);
        service_stream_pad_watch();
    }
    if (preflight_auto_resume_.exchange(false, std::memory_order_acq_rel)) {
        resume_preflight_launch();
    }
    if (last_pad_activity_.exchange(false, std::memory_order_acq_rel)) {
        const uint16_t btns = last_pad_pressed_buttons_.exchange(0, std::memory_order_acq_rel);
        const bool ps = last_input_ps_.load(std::memory_order_acquire);
        const auto mapped = apply_controller_layout(gamepad_from_buttons(btns), layout_atomic_.load());
        const bool x_pressed = (mapped.buttons & GamepadButton::kX) != 0;
        const char *btn_name = nullptr;
        if (btns & GamepadButton::kA) btn_name = ps ? "Cross" : "A";
        else if (btns & GamepadButton::kB) btn_name = ps ? "Circle" : "B";
        else if (btns & GamepadButton::kX) btn_name = ps ? "Square" : "X";
        else if (btns & GamepadButton::kY) btn_name = ps ? "Triangle" : "Y";
        else if (btns & GamepadButton::kLB) btn_name = ps ? "L1" : "LB";
        else if (btns & GamepadButton::kRB) btn_name = ps ? "R1" : "RB";
        else if (btns & GamepadButton::kMenu) btn_name = ps ? "Options" : "Menu";
        else if (btns & GamepadButton::kView) btn_name = ps ? "Create" : "View";
        else if (btns & GamepadButton::kUp) btn_name = "D-Pad Up";
        else if (btns & GamepadButton::kDown) btn_name = "D-Pad Down";
        else if (btns & GamepadButton::kLeft) btn_name = "D-Pad Left";
        else if (btns & GamepadButton::kRight) btn_name = "D-Pad Right";
        else if (btns & GamepadButton::kLS) btn_name = "L3";
        else if (btns & GamepadButton::kRS) btn_name = "R3";
        bool quick_launch = false;
        bool skipped_boot_pad = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (screen_ == Screen::BootIntro && btn_name) {
                const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
                if (boot_intro_.can_skip(cur_s)) skipped_boot_pad = finish_boot_intro_locked();
            } else if (screen_ == Screen::Pair && btn_name) {
                last_pad_test_label_ = btn_name;
                last_pad_test_ms_ = steady_now_ms();
                mark_ui_dirty();
            } else if (x_pressed && !preflight_state_.open &&
                       (screen_ == Screen::Home || screen_ == Screen::Library ||
                        screen_ == Screen::GameDetail)) {
                quick_launch = true;
            }
        }
        if (skipped_boot_pad) stop_boot_chime();
        if (quick_launch) quick_launch_focused();
    }
    bool try_play_now = false;
    bool stop_chime_now = false;
    bool wait_timed_out = false;
    double wait_now_s = 0.0;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (boot_intro_.active) {
            const bool skip_req = boot_intro_skip_requested_.exchange(false, std::memory_order_acq_rel);
            const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
            if (skip_req) {
                stop_chime_now = finish_boot_intro_locked();
            } else if (!boot_intro_.started) {
                if (settings_.startup_sound == 0 || !boot_chime_try_play_) {
                    boot_intro_.release_frame0(cur_s);
                } else {
                    boot_intro_.note_wait_start(cur_s);
                    wait_now_s = cur_s;
                    try_play_now = true;
                }
            } else if (boot_intro_.expired(cur_s)) {
                stop_chime_now = finish_boot_intro_locked();
            }
        }
    }
    if (try_play_now) {
        const bool audio_ready = try_play_boot_chime();
        bool cancel_late_synth = false;
        if (audio_ready) {
            // Capture a fresh monotonic timestamp strictly after audio playback is queued.
            const double started_s = static_cast<double>(steady_now_us()) / 1000000.0;
            std::lock_guard<std::mutex> lock(m_);
            boot_intro_.release_frame0(started_s);
        } else {
            std::lock_guard<std::mutex> lock(m_);
            if (boot_intro_.wait_timed_out(wait_now_s)) {
                wait_timed_out = true;
                boot_chime_failed_ = true;
                cancel_late_synth = true;
                boot_intro_.release_frame0(static_cast<double>(steady_now_us()) / 1000000.0);
            }
        }
        if (wait_timed_out) LOGW("audio", "Boot chime timed out waiting for synthesis");
        if (cancel_late_synth || wait_timed_out) stop_boot_chime();
    }
    if (stop_chime_now) stop_boot_chime();
    bool dirty = ui_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
                 rejected_.load() || (after_cancel_.load() && worker_.finished());
    Screen screen = Screen::Busy;
    bool animating = false;
    bool pip_active = false;
    bool settled_edge = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        screen = screen_;
        settled_edge = (screen != Screen::Streaming) && motion_.consume_settled_edge(t);
        if (settled_edge) {
            prev_hero_tex_ = nullptr;
            home_.prev_hero_art = nullptr;
            home_.hero_blend = 1.0f;
        }
        animating = shell_animating_locked(screen_, t);
        pip_active = session_overlay_ && stream_ != nullptr;
    }
    bool art_pending = false;
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_pending = !art_decode_out_.empty();
    }
    if (screen == Screen::Streaming) {
        ui_.release_cached_layer();
        {
            std::lock_guard<std::mutex> lock(m_);
            prev_hero_tex_ = nullptr;
            home_.prev_hero_art = nullptr;
            home_.hero_blend = 1.0f;
            motion_.reset_for_streaming();
        }
        streaming_screen_.store(true, std::memory_order_release);
        return process_streaming_frame(t);
    }
    const bool housekeeping_due = last_shell_housekeeping_ms_ == 0 ||
                                  now_ms - last_shell_housekeeping_ms_ >= kShellHousekeepingMs;
    if (!dirty && !animating && !settled_edge && !art_pending && !housekeeping_due && !toast_due &&
        events == 0)
        return true;
    const bool bg_allowed = background_allowed_.load(std::memory_order_acquire);
    if (housekeeping_due) {
        last_shell_housekeeping_ms_ = now_ms;
        tick_tv_pair_modal_countdown();
        tick_tv_approval_modal_countdown();
        if (pip_active) service_stream_events();
        if ((screen == Screen::Home || screen == Screen::Consoles ||
             (screen == Screen::Settings && region_refresh_pending_)) &&
            bg_allowed)
            maybe_refresh();
        if (bg_allowed) update_art();
        if ((screen == Screen::Home || screen == Screen::SignIn) && bg_allowed) maybe_auto_update_check();
    } else if ((art_pending || dirty) && bg_allowed) {
        update_art();
    }
    if (bg_allowed) poll_update_check();
    if (housekeeping_due || dirty || toast_due || events != 0) update_toast_clock();
    screen = current();
    if (screen == Screen::Streaming) {
        ui_.release_cached_layer();
        {
            std::lock_guard<std::mutex> lock(m_);
            prev_hero_tex_ = nullptr;
            home_.prev_hero_art = nullptr;
            home_.hero_blend = 1.0f;
            motion_.reset_for_streaming();
        }
        streaming_screen_.store(true, std::memory_order_release);
        return process_streaming_frame(t);
    }
    dirty = ui_dirty_.exchange(false, std::memory_order_acq_rel);
    const bool draw_now = dirty || animating || settled_edge || pending_ui_screenshot_ || rejected_.load() ||
                          (after_cancel_.load() && worker_.finished());
    if (draw_now) draw(screen, t);
    if (diagnostics_) {
        const std::string sid = screen_id(screen);
        if (sid != last_diag_screen_) {
            last_diag_screen_ = sid;
            diagnostics_->record_event({"screen", sid, ""});
        }
    }
    return true;
}

// Caller holds m_: gameplay owns live input; menus, overlays, PiP and background hand input to
// the shell path and neutralize the game stream once. Closing resumes the current physical state.
void App::refresh_input_live_locked() {
    const bool cast_live = !app_backgrounded_ && google_cast_ != nullptr &&
                           screen_ == Screen::GoogleCastController && !google_cast_ctrl_.confirm_open;
    const bool live = !app_backgrounded_ && stream_ != nullptr && screen_ == Screen::Streaming &&
                      !menu_open_ && !cast_modal_.open && !google_cast_modal_.open && !session_overlay_;
    gameplay_input_active_.store(live || cast_live, std::memory_order_release);
    const bool captured = !(live || cast_live);
    std::lock_guard<std::mutex> mode_lock(input_mode_mutex_);
    if (captured == shell_captured_.load(std::memory_order_acquire)) {
        if (!captured && !game_input_.live()) {
            // A stream attached while the path was already in gameplay mode: restore live state.
            game_input_.set_live(true);
        }
        return;
    }
    if (captured) {
        const auto pads = game_input_.neutralize_and_snapshot();
        shell_captured_.store(true, std::memory_order_release);
        (void)shell_input_.take_ui_actions();
        shell_input_.restore_physical_pads(pads, false, false);
    } else {
        const auto pads = shell_input_.physical_pads();
        (void)shell_input_.take_ui_actions();
        shell_captured_.store(false, std::memory_order_release);
        game_input_.resume_from_snapshot(pads);
    }
}

// OS foreground/background: pause media and release input while the app is hidden, then
// restore the prior live/paused state and exclusive hint on return.
void App::set_app_background(bool background) {
    if (app_backgrounded_ == background) return;
    app_backgrounded_ = background;
    bool pause_session = false;
    bool resume_session_state = false;
    bool pip_live = false;
    bool have_stream = false;
    if (background) {
        bool finished_boot = false;
        bool stop_chime = false;
        const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (boot_intro_.should_finish_on_background(cur_s)) {
                finished_boot = finish_boot_intro_locked();
            } else {
                boot_intro_.note_background(cur_s);
            }
            stop_chime = boot_intro_.should_stop_chime_on_background(finished_boot, boot_chime_started_);
            release_pad_locked();
            have_stream = stream_ != nullptr;
            if (stream_ && stream_->running() && !pip_paused_) {
                app_paused_stream_ = true;
                pause_session = true;
            }
            refresh_input_live_locked();
        }
        reset_guide_detectors();
        if (stop_chime) stop_boot_chime();
        window_.set_gamepad_exclusive(false);
        cloudgame_on_ = false;
        ui_.release_cached_layer();
        if (pause_session) {
            sink_.set_background(true);
            session_use_case_.set_background(true);
        }
        set_companion_background(true);
        set_google_cast_background(true);
        refresh_background_gate();
        mark_ui_dirty();
        LOGI("main", "App entered background");
        return;
    }
    bool finished_boot = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
        if (boot_intro_.consume_long_background(cur_s)) finished_boot = finish_boot_intro_locked();
        resume_session_state = app_paused_stream_;
        app_paused_stream_ = false;
        have_stream = stream_ != nullptr;
        pip_live = stream_ && session_overlay_ && pip_live_ && !pip_paused_;
        refresh_input_live_locked();
    }
    if (finished_boot) stop_boot_chime();
    if (pip_live) {
        const screens::PipRect r = screens::pip_rect(ui_);
        set_ndl_display_rect(r);
    } else if (have_stream) {
        set_ndl_fullscreen();
    }
    if (resume_session_state) {
        sink_.set_background(false);
        session_use_case_.set_background(false);
    }
    set_companion_background(false);
    set_google_cast_background(false);
    refresh_background_gate();
    drew_transparent_ = false;
    drew_stream_menu_ = false;
    mark_ui_dirty();
    mark_stream_dirty();
    LOGI("main", "App entered foreground");
}

void App::refresh_input_live() {
    std::lock_guard<std::mutex> lock(m_);
    refresh_input_live_locked();
}

void App::on_stream_created(Stream *stream) {
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_ = stream;
        stream_live_.store(stream, std::memory_order_release);
        if (stream) defer_startup_refresh_locked();
    }
    if (stream) {
        boot_intro_skip_requested_.store(true, std::memory_order_release);
        suspend_background_work();
        ports::GamepadInputPort *gamepad_input = static_cast<ports::GamepadInputPort *>(stream);
        game_input_.set_stream_sink([gamepad_input](const GamepadState pads[4], uint8_t mask) {
            gamepad_input->set_input_state(pads, mask);
        });
    } else {
        game_input_.set_stream_sink({});
    }
    refresh_input_live();
    wake_ui();
}

application::SessionActivity App::session_activity_locked() const {
    application::SessionActivity activity;
    activity.stream_present = stream_ != nullptr;
    activity.session_overlay = session_overlay_;
    activity.pip_live = pip_live_;
    activity.pip_paused = pip_paused_;
    activity.session_use_case_active = session_use_case_.active();
    return activity;
}

bool App::shell_background_visible_locked() const {
    if (app_backgrounded_) return false;
    switch (screen_) {
        case Screen::Home:
        case Screen::Library:
        case Screen::Consoles:
        case Screen::GameDetail:
        case Screen::Settings:
        case Screen::Pair:
            return true;
        default:
            return false;
    }
}

void App::suspend_background_work() {
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_allowed_.store(false, std::memory_order_release);
        background_suspended_.store(true, std::memory_order_release);
    }
    background_writes_.drain();
    art_.suspend();
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        for (const auto &job : art_decode_in_) art_.release_image(job.key);
        art_decode_in_.clear();
        for (const auto &dec : art_decode_out_) art_.release_image(dec.key);
        art_decode_out_.clear();
    }
    art_decode_cv_.notify_all();
}

void App::resume_background_work() {
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_allowed_.store(true, std::memory_order_release);
        background_suspended_.store(false, std::memory_order_release);
    }
    art_.resume();
    art_req_dirty_.store(true, std::memory_order_release);
    art_hash_valid_ = false;
    art_decode_cv_.notify_all();
}

void App::begin_background_join() {
    cancel_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_join_blocked_.store(true, std::memory_order_release);
    }
    background_writes_.drain();
    {
        std::lock_guard<std::mutex> lock(m_);
        defer_startup_refresh_locked();
    }
}

void App::end_background_join() {
    std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
    background_join_blocked_.store(false, std::memory_order_release);
}

void App::defer_startup_refresh_locked() {
    const auto next = application::defer_startup_refresh_state(
        startup_refreshing_, startup_refresh_deferred_.load(std::memory_order_acquire));
    if (!next.changed) return;
    startup_refreshing_ = next.refreshing;
    startup_refresh_deferred_.store(next.deferred, std::memory_order_release);
    if (next.dismiss_toast) toasts_.dismiss("home_refresh");
    mark_ui_dirty();
}

void App::refresh_background_gate() {
    if (std::this_thread::get_id() != ui_thread_id_) return;
    bool allowed = false;
    bool was_suspended = false;
    bool was_allowed = background_allowed_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(m_);
        application::BackgroundWorkGate gate;
        gate.session = session_activity_locked();
        gate.app_backgrounded = app_backgrounded_;
        const bool base = application::background_work_allowed(gate);
        was_suspended = background_suspended_.load(std::memory_order_acquire);
        const bool shell_visible = shell_background_visible_locked();
        allowed = base && (!was_suspended || application::background_resume_allowed(gate, shell_visible));
        if (!allowed) defer_startup_refresh_locked();
    }
    if (!allowed) {
        if (was_allowed || background_allowed_.load(std::memory_order_acquire) || !was_suspended)
            suspend_background_work();
        return;
    }
    if (!was_allowed || was_suspended) {
        resume_background_work();
        mark_ui_dirty();
    }
    service_deferred_background_work();
}

void App::service_deferred_background_work() {
    if (std::this_thread::get_id() != ui_thread_id_) return;
    if (!startup_refresh_deferred_.load(std::memory_order_acquire)) return;
    bool started_ui = false;
    {
        std::unique_lock<std::mutex> thread_lock(startup_bg_mutex_, std::defer_lock);
        if (nonblocking_wait_) {
            if (!thread_lock.try_lock()) return;
        } else {
            thread_lock.lock();
        }
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        if (!startup_refresh_deferred_.load(std::memory_order_acquire)) return;
        if (!background_allowed_.load(std::memory_order_acquire) ||
            background_suspended_.load(std::memory_order_acquire))
            return;
        std::lock_guard<std::mutex> lock(m_);
        if (screen_ != Screen::Home) return;
        application::BackgroundWorkGate gate;
        gate.session = session_activity_locked();
        gate.app_backgrounded = app_backgrounded_;
        if (!application::background_resume_allowed(gate, shell_background_visible_locked())) return;
        bool has_pending = false;
        {
            std::lock_guard<std::mutex> pending_lock(startup_pending_mutex_);
            has_pending = startup_pending_.valid;
        }
        if (has_pending) {
            startup_refresh_deferred_.store(false, std::memory_order_release);
            return;
        }
        if (!sign_in_.has_session()) {
            startup_refresh_deferred_.store(false, std::memory_order_release);
            return;
        }
        const auto started = startup_refresh_started_.time_since_epoch().count() != 0
                                 ? startup_refresh_started_
                                 : std::chrono::steady_clock::now();
        const std::string picture_url = startup_refresh_cached_picture_url_;
        if (!spawn_startup_background_locked([this, started, picture_url](uint32_t epoch) {
                job_startup_refresh(started, picture_url, epoch);
            }))
            return;
        startup_refresh_deferred_.store(false, std::memory_order_release);
        startup_refreshing_ = true;
        toasts_.push("home_refresh", i18n::tr("Refreshing Home..."), clock_.monotonic_ms(), 15000);
        started_ui = true;
    }
    if (started_ui) mark_ui_dirty();
}

void App::request_refresh() {
    last_refresh_ms_ = clock_.monotonic_ms() - 60000;
    wake_ui();
}

application::ControllerInputUpdate App::update_pad_input(int index, const GamepadState &raw, bool present,
                                                        const std::string &name, bool playstation) {
    std::lock_guard<std::mutex> mode_lock(input_mode_mutex_);
    if (shell_captured_.load(std::memory_order_acquire)) {
        return shell_input_.update_pad(index, raw, present, name, playstation, true);
    }
    return game_input_.update_pad(index, raw, present, name, playstation, false);
}

application::ControllerInputState::Snapshot App::active_input_snapshot() const {
    if (shell_captured_.load(std::memory_order_acquire)) return shell_input_.snapshot();
    return game_input_.snapshot();
}

// Starts the platform gamepad backend (up to 4 pads for local co-op and hotplug).
void App::start_gamepads() {
    gamepads_.start([this](int index, const GamepadState &raw, bool present, const std::string &name,
                           bool playstation) {
        if (index < 0 || index >= 4) return;
        const bool is_virtual = gamepads_.is_virtual_pad(index);
        const bool phys_present = present && !is_virtual;
        const bool ps = phys_present && playstation;
        const auto update = update_pad_input(index, raw, present, name, ps);
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
        if (google_cast_ != nullptr &&
            google_cast_controller_active_.load(std::memory_order_acquire) &&
            !google_cast_controller_confirm_open_.load(std::memory_order_acquire) &&
            index == 0) {
            const GamepadState mapped =
                present ? (is_virtual ? raw
                                      : apply_controller_layout(
                                            raw, layout_atomic_.load(std::memory_order_acquire)))
                        : GamepadState{};
            google_cast_->send_input(mapped);
        }
#endif
        const uint8_t bit = static_cast<uint8_t>(1u << index);
        const uint8_t old_pads =
            phys_present
                ? physical_pads_mask_.fetch_or(bit, std::memory_order_acq_rel)
                : physical_pads_mask_.fetch_and(static_cast<uint8_t>(~bit),
                                                std::memory_order_acq_rel);
        const uint8_t new_pads = phys_present ? static_cast<uint8_t>(old_pads | bit)
                                              : static_cast<uint8_t>(old_pads & ~bit);
        const bool guide = present && (raw.buttons & GamepadButton::kGuide) != 0;
        const uint8_t old_guide =
            guide ? physical_guide_mask_.fetch_or(bit, std::memory_order_acq_rel)
                  : physical_guide_mask_.fetch_and(static_cast<uint8_t>(~bit),
                                                   std::memory_order_acq_rel);
        const uint8_t new_guide = guide ? static_cast<uint8_t>(old_guide | bit)
                                        : static_cast<uint8_t>(old_guide & ~bit);
        const bool chord = present && (raw.buttons & GamepadButton::kView) != 0 &&
                           (raw.buttons & GamepadButton::kMenu) != 0;
        const uint8_t old_chord =
            chord ? physical_chord_mask_.fetch_or(bit, std::memory_order_acq_rel)
                  : physical_chord_mask_.fetch_and(static_cast<uint8_t>(~bit),
                                                   std::memory_order_acq_rel);
        const uint8_t new_chord = chord ? static_cast<uint8_t>(old_chord | bit)
                                        : static_cast<uint8_t>(old_chord & ~bit);
        if (new_guide != old_guide || new_chord != old_chord) {
            note_guide_hold_input();
        }
        if (update.presence_changed || new_pads != old_pads) {
            if (update.presence_changed) {
                LOGI("input", "Gamepad %d %s (%s)", index, present ? "connected" : "disconnected", name.c_str());
            }
            if (stream_live_.load(std::memory_order_acquire) != nullptr) {
                request_shell_event(shell_event::kCoop);
            }
        }
        const bool captured = shell_captured_.load(std::memory_order_acquire);
        if (!captured) {
            // Pure gameplay: guide long-hold is the only shell wake; ordinary pad activity stays
            // on the game input path without shell work.
            return;
        }
        if (!update.ui_actions.empty()) wake_ui_controller();
        bool hint_changed = false;
        const bool any_input =
            phys_present && (raw.buttons || raw.lx || raw.ly || raw.rx || raw.ry || raw.lt || raw.rt);
        if (any_input) {
            const bool was_pad = last_input_pad_.exchange(true);
            const bool was_ps = last_input_ps_.exchange(ps);
            if (!was_pad || was_ps != ps) hint_changed = true;
        }
        const uint16_t prev_btns =
            last_pad_buttons_.exchange(phys_present ? raw.buttons : 0, std::memory_order_acq_rel);
        const uint16_t newly_pressed = phys_present ? static_cast<uint16_t>(raw.buttons & ~prev_btns) : 0;
        if (phys_present && (update.presence_changed || any_input) &&
            preflight_open_.load(std::memory_order_acquire)) {
            preflight_auto_resume_.store(true, std::memory_order_release);
            wake_ui();
        }
        if (newly_pressed != 0) {
            last_pad_pressed_buttons_.fetch_or(newly_pressed, std::memory_order_acq_rel);
            last_pad_activity_.store(true, std::memory_order_release);
            wake_ui();
        } else if ((update.presence_changed || hint_changed) && update.ui_actions.empty()) {
            wake_ui();
        }
    });
}

void App::drain_pad_ui() {
    if (!shell_input_.has_ui_actions()) return;
    std::vector<UiAction> keys = shell_input_.take_ui_actions();
    if (!keys.empty()) clear_pointer_hover();
    for (UiAction k : keys) {
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_ &&
            !cast_modal_open_atomic_.load(std::memory_order_acquire))
            continue;
        on_key(k);
    }
}

void App::shutdown() {
    if (detached_teardown_) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    worker_.clear_pending();
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_join_blocked_.store(true, std::memory_order_release);
    }
    bool detached = false;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::defer_lock);
        if (nonblocking_wait_) {
            if (!lock.try_lock()) {
                // A worker thread holds the lock across startup_bg_thread_.join(); never block
                // the browser main thread on it. The cancelled background task will finish on
                // its own while the runtime stays allocated.
                detached = true;
            } else {
                if (startup_bg_thread_.joinable()) {
                    if (startup_bg_done_.load(std::memory_order_acquire)) {
                        startup_bg_thread_.join();
                    } else {
                        startup_bg_thread_.detach();
                        detached = true;
                    }
                }
                startup_bg_done_.store(true, std::memory_order_release);
            }
        } else {
            lock.lock();
            if (startup_bg_thread_.joinable()) startup_bg_thread_.join();
            startup_bg_done_.store(true, std::memory_order_release);
        }
    }
    if (worker_.finish_or_detach()) detached = true;
    if (detached) {
        // main_tizen skips destroying App and its referenced services when this is set, so
        // detached threads cannot touch freed state during fatal or page-unload teardown.
        detached_teardown_ = true;
        return;
    }
    stop_boot_chime();
    gamepads_.stop();
    if (stop_guide_timer()) detached = true;
    if (stop_social_worker()) detached = true;
    update_port_.cancel();
    if (join_or_detach_thread(update_thread_, nonblocking_wait_,
                              update_thread_done_.load(std::memory_order_acquire))) {
        detached = true;
    }
    if (join_or_detach_thread(browser_thread_, nonblocking_wait_,
                              browser_thread_done_.load(std::memory_order_acquire))) {
        detached = true;
    }
    if (stop_art_decoder()) detached = true;
    shutdown_companion(detached);
    shutdown_google_cast(detached);
    if (detached) {
        // Keep App and referenced services alive while detached helper threads finish on Tizen.
        detached_teardown_ = true;
        return;
    }
    background_writes_.drain();
    {
        std::lock_guard<std::mutex> lock(m_);
        defer_startup_refresh_locked();
    }
    if (add_account_active_.exchange(false, std::memory_order_acq_rel)) {
        std::string staging_id;
        {
            std::lock_guard<std::mutex> lock(m_);
            staging_id = std::move(add_account_staging_id_);
            add_account_prev_id_.clear();
        }
        if (!staging_id.empty()) storage::AccountRosterStore::purge_account_files(storage_, staging_id);
    }
    stop_stream();
    stream_adapter_.shutdown_teardown();
    stream_adapter_.set_stream_observer({});
    sink_.set_wake_callback({});
    if (diagnostics_) diagnostics_->set_wake_callback({});
}

bool App::handle_sdl_event(const SDL_Event &e) {
    if (e.type == SDL_QUIT) {
        quit_ = true;
        return true;
    }
    if (e.type == SDL_RENDER_TARGETS_RESET) {
        ui_.release_cached_layer();
        drew_stream_menu_ = false;
        drew_transparent_ = false;
        mark_ui_dirty();
        mark_stream_dirty();
        LOGI("ui", "SDL render targets reset; cached layer invalidated");
        return true;
    }
    if (e.type == SDL_RENDER_DEVICE_RESET) {
        handle_render_device_reset();
        return true;
    }
    if (e.type == SDL_APP_WILLENTERBACKGROUND || e.type == SDL_APP_DIDENTERBACKGROUND) {
        set_app_background(true);
        return true;
    }
    if (e.type == SDL_APP_WILLENTERFOREGROUND || e.type == SDL_APP_DIDENTERFOREGROUND) {
        set_app_background(false);
        return true;
    }
    if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_HIDDEN ||
                                      e.window.event == SDL_WINDOWEVENT_SHOWN)) {
        set_app_background(e.window.event == SDL_WINDOWEVENT_HIDDEN);
        return true;
    }
    if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                                      e.window.event == SDL_WINDOWEVENT_RESIZED)) {
        on_viewport_changed();
        return true;
    }
    if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_EXPOSED) {
        ui_.refresh_render_state();
        drew_transparent_ = false;
        drew_stream_menu_ = false;
        mark_ui_dirty();
        mark_stream_dirty();
        return true;
    }
    if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_LEAVE) {
        clear_pointer_hover();
        if (cursor_shown_) {
            SDL_ShowCursor(SDL_DISABLE);
            cursor_shown_ = false;
            mark_ui_dirty();
        }
        return true;
    }
    if (e.type == SDL_MOUSEMOTION) {
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_ &&
            !cast_modal_open_atomic_.load(std::memory_order_acquire) &&
            !stream_pad_lost_overlay_.load(std::memory_order_acquire) &&
            !stream_external_bar_visible())
            return true;
        set_pointer_from_window(e.motion.x, e.motion.y, e.motion.windowID);
        return true;
    }
    if (e.type == SDL_MOUSEWHEEL) {
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_ &&
            !cast_modal_open_atomic_.load(std::memory_order_acquire) &&
            !stream_pad_lost_overlay_.load(std::memory_order_acquire))
            return true;
        int wy = e.wheel.y;
        if (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) wy = -wy;
        if (wy != 0) {
            // Positive wheel.y scrolls content up (same sign as dragging finger down = positive dy).
            scroll_pointer_logical(static_cast<float>(wy) * 96.0f);
        }
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
        bool in_boot = false;
        bool skipped_boot = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (screen_ == Screen::BootIntro) {
                in_boot = true;
                const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
                if (boot_intro_.can_skip(cur_s)) skipped_boot = finish_boot_intro_locked();
            }
        }
        if (in_boot) {
            if (skipped_boot) stop_boot_chime();
            return true;
        }
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_ &&
            !cast_modal_open_atomic_.load(std::memory_order_acquire) &&
            !stream_pad_lost_overlay_.load(std::memory_order_acquire) &&
            !stream_external_bar_visible())
            return true;
        set_pointer_from_window(e.button.x, e.button.y, e.button.windowID);
        int hit = ui_.hit_at(pointer_x_, pointer_y_);
        if (hit) dispatch_pointer(hit);
        return true;
    }
    if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) return true;
    if (e.type == SDL_KEYDOWN) {
        bool in_boot = false;
        bool skipped_boot = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (screen_ == Screen::BootIntro) {
                in_boot = true;
                const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
                if (boot_intro_.can_skip(cur_s)) skipped_boot = finish_boot_intro_locked();
            }
        }
        if (in_boot) {
            if (skipped_boot) stop_boot_chime();
            return true;
        }
    }
    if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_ &&
        !cast_modal_open_atomic_.load(std::memory_order_acquire)) {
        if (stream_pad_lost_overlay_.load(std::memory_order_acquire)) {
            if (e.type != SDL_KEYDOWN) return true;
            const UiAction act =
                platform_.map_key(static_cast<int>(e.key.keysym.scancode), static_cast<int>(e.key.keysym.sym));
            if (act == UiAction::Confirm || act == UiAction::Back || act == UiAction::Exit) {
                std::lock_guard<std::mutex> lock(m_);
                if (stream_pad_watch_.dismiss()) {
                    stream_pad_lost_overlay_.store(false, std::memory_order_release);
                    if (!menu_open_) clear_pointer_hover();
                    mark_stream_dirty();
                }
            }
            return true;
        }
        stream_key(e.key, e.type == SDL_KEYDOWN);
        return true;
    }
    if (e.type != SDL_KEYDOWN) return true;
    clear_pointer_hover();
    if (last_input_pad_.exchange(false)) mark_ui_dirty();
    last_input_ps_ = false;
    if (cast_modal_open_atomic_.load(std::memory_order_acquire) && handle_cast_modal_text_key(e.key)) {
        return true;
    }
    const int sc = static_cast<int>(e.key.keysym.scancode);
    const int sym = static_cast<int>(e.key.keysym.sym);
    if (sc == SDL_SCANCODE_AUDIOPLAY || sym == SDLK_AUDIOPLAY || sym == 415 || sym == 10252) {
        quick_launch_focused();
        return true;
    }
    on_key(platform_.map_key(sc, sym));
    return true;
}

App::Screen App::current() {
    std::lock_guard<std::mutex> lock(m_);
    return screen_;
}

void App::set_screen(App::Screen s) {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (s != Screen::Busy) busy_meta_.clear();
        screen_ = s;
        streaming_screen_.store(s == Screen::Streaming, std::memory_order_release);
        normalize_shell_focus_locked();
    }
    if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
    wake_ui();
}

// Starts `job` on the worker thread (after the previous one), showing a busy screen titled
// `busy_title` unless it is empty.
void App::run(std::function<void()> job, const std::string &busy_title, bool stop_session,
              bool show_log, const ui::BusyLaunchMeta *launch_meta, bool error_show_log) {
    if (stop_session) {
        std::lock_guard<std::mutex> lock(m_);
        if (stream_) stream_->cancel();
    }
    begin_background_join();
    std::optional<ui::BusyLaunchMeta> meta;
    if (launch_meta) meta = *launch_meta;
    auto start = [this, job = std::move(job), busy_title = std::string(busy_title), stop_session, show_log,
                  meta = std::move(meta), error_show_log]() mutable {
        start_worker_run(std::move(job), std::move(busy_title), stop_session, show_log, std::move(meta),
                         error_show_log);
    };
    std::function<void()> continuation = [this, start = std::move(start)]() mutable {
        end_background_join();
        start();
    };
    if (queue_ui_worker_transition(continuation)) return;
    finish_worker();
    end_background_join();
    continuation();
}

bool App::queue_ui_worker_transition(std::function<void()> &continuation) {
    if (!nonblocking_wait_) return false;
    bool startup_busy = false;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            startup_busy = true;
        } else if (startup_bg_thread_.joinable()) {
            if (startup_bg_done_.load(std::memory_order_acquire)) {
                startup_bg_thread_.join();
            } else {
                startup_busy = true;
            }
        }
    }
    if (!worker_.defer_for_background(nonblocking_wait_, startup_busy, continuation)) {
        worker_.clear_pending();
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_join_blocked_.store(true, std::memory_order_release);
    }
    wake_ui();
    return true;
}

bool App::defer_ui_worker_transition(std::function<void()> continuation) {
    return queue_ui_worker_transition(continuation);
}

void App::start_worker_run(std::function<void()> job, std::string busy_title, bool stop_session, bool show_log,
                           std::optional<ui::BusyLaunchMeta> launch_meta, bool error_show_log) {
    if (stop_session) stop_stream();  // a failed attempt may have left a session open
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = false;
        busy_show_log_ = show_log;
        run_error_show_log_ = error_show_log;
        busy_meta_.apply_for_run(launch_meta ? &*launch_meta : nullptr);
        launch_progress_.reset();
        if (launch_meta && !launch_meta->hero_product_id.empty()) art_hash_valid_ = false;
        if (!busy_title.empty()) {
            busy_title_ = std::move(busy_title);
            busy_detail_.clear();
            set_boot_target_screen_locked(Screen::Busy);
            streaming_screen_.store(false, std::memory_order_release);
        }
    }
    if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
    wake_ui();
    worker_.start(
        [this, job = std::move(job)] {
            http::CancelScope cancel_scope([this] { return cancel_.load(std::memory_order_acquire); });
            bool failed = false;
            try {
                job();
            } catch (const Stream::Cancelled &) {
                LOGI("main", "Connection cancelled");
            } catch (const std::exception &e) {
                failed = true;
                LOGE("main", "%s", e.what());
                std::string title, alt_label;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    title = failure_title_;
                    alt_label = err_alt_label_;
                }
                show_error(title, e.what(), "Try again", alt_label.empty() ? nullptr : alt_label.c_str());
            }
            if (!failed) {
                std::lock_guard<std::mutex> lock(m_);
                err_focus_ = 0;
                err_alt_label_.clear();
                on_error_alt_ = nullptr;
            }
        },
        [this] { wake_ui(); });
}

void App::launch_signin_browser() {
    std::string uri;
    std::string code;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (screen_ != Screen::SignIn) return;
        if (!ports::can_open_signin_in_browser(platform_.capabilities(), signin_.code)) return;
        uri = signin_.uri.empty() ? "https://www.microsoft.com/link" : signin_.uri;
        code = signin_.code;
    }
    if (browser_running_.load(std::memory_order_acquire)) return;
    const std::string url = screens::signin_qr_url(uri, code);
    if (browser_thread_.joinable()) browser_thread_.join();
    browser_running_.store(true, std::memory_order_release);
    signin_browser_result_pending_.store(false, std::memory_order_release);
    signin_browser_code_ = code;
    browser_thread_done_.store(false, std::memory_order_release);
    browser_thread_ = std::thread([this, url, code] {
        ThreadDoneGuard done{browser_thread_done_};
        const bool copied = platform_.copy_to_clipboard(code);
        const bool opened = platform_.open_url(url);
        signin_browser_copied_ = copied;
        signin_browser_ok_ = opened;
        signin_browser_result_pending_.store(true, std::memory_order_release);
        wake_ui();
    });
}

void App::poll_signin_browser_launch() {
    if (!signin_browser_result_pending_.exchange(false, std::memory_order_acq_rel)) return;
    if (browser_thread_.joinable()) browser_thread_.join();
    browser_running_.store(false, std::memory_order_release);
    const std::string launched_code = std::move(signin_browser_code_);
    signin_browser_code_.clear();
    std::lock_guard<std::mutex> lock(m_);
    if (screen_ != Screen::SignIn || signin_.code != launched_code) return;
    signin_.browser_opened = signin_browser_ok_;
    signin_.code_copied = signin_browser_copied_;
    if (signin_browser_ok_) {
        signin_.error.clear();
    } else {
        signin_.error = signin_browser_copied_
                            ? i18n::tr("Couldn't open browser. Code copied to clipboard.")
                            : i18n::tr("Couldn't open browser. Enter the code manually.");
    }
    mark_ui_dirty();
}

void App::on_key(UiAction k) {
    mark_ui_dirty();
    if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
    {
        std::unique_lock<std::mutex> lock(m_);
        if (tv_approval_modal_.open) {
            tv_approval_modal_key_locked(k, lock);
            return;
        }
        if (tv_pair_modal_.open) {
            tv_pair_modal_key_locked(k, lock);
            return;
        }
        if (cast_modal_.open) {
            cast_modal_key_locked(k, lock);
            return;
        }
        if (google_cast_modal_.open) {
            google_cast_modal_key_locked(k, lock);
            return;
        }
    }
    switch (current()) {
        case Screen::BootIntro: {
            bool skipped = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
                if (boot_intro_.can_skip(cur_s)) skipped = finish_boot_intro_locked();
            }
            if (skipped) stop_boot_chime();
            break;
        }
        case Screen::SignIn: {
            bool do_open = false;
            bool do_cancel = false;
            bool do_quit = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                const bool can_open =
                    ports::can_open_signin_in_browser(platform_.capabilities(), signin_.code);
                const bool can_cancel = add_account_active_.load(std::memory_order_acquire);
                if (k == UiAction::Back || k == UiAction::Exit) {
                    if (can_cancel) do_cancel = true;
                    else do_quit = true;
                } else if (can_open && can_cancel &&
                           (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left ||
                            k == UiAction::Right)) {
                    signin_.focus = (signin_.focus == 0) ? 1 : 0;
                    mark_ui_dirty();
                } else if (k == UiAction::Confirm) {
                    if (can_open && (!can_cancel || signin_.focus == 0)) {
                        do_open = true;
                    } else if (can_cancel && (!can_open || signin_.focus == 1)) {
                        do_cancel = true;
                    }
                }
            }
            if (do_open) launch_signin_browser();
            else if (do_cancel) cancel_add_account();
            else if (do_quit) quit_ = true;
            break;
        }
        case Screen::Busy:
            if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Confirm) {
                std::lock_guard<std::mutex> lock(m_);
                if (k == UiAction::Confirm && busy_meta_.empty()) break;
                cancel_ = true;
                if (stream_) stream_->cancel();
                busy_title_ = "Cancelling\xE2\x80\xA6";
                busy_detail_.clear();
                after_cancel_ = true;
            }
            break;
        case Screen::Home:
            home_key(k);
            break;
        case Screen::Library:
            library_key(k);
            break;
        case Screen::Consoles:
            consoles_key(k);
            break;
        case Screen::GameDetail:
            detail_key(k);
            break;
        case Screen::Settings:
            settings_key(k);
            break;
        case Screen::Pair:
            pair_key(k == UiAction::Menu ? UiAction::Back : k);
            break;
        case Screen::CompanionController:
            companion_controller_key(k);
            break;
        case Screen::GoogleCastController:
            google_cast_controller_key(k);
            break;
        case Screen::Streaming: {  // only reached with the in-stream menu open
            if (stream_confirm_ != 0) {
                if (k == UiAction::Back || k == UiAction::Exit) {
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                } else if (k == UiAction::Confirm) {
                    int action = stream_confirm_;
                    bool do_it = stream_dialog_focus_ == 0;
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                    if (do_it && action == 1) {
                        set_menu_open(false);
                        stop_stream();
                        set_screen(Screen::Home);
                        request_refresh();
                        last_stats_ = std::chrono::steady_clock::now();
                    } else if (do_it && action == 2) {
                        set_menu_open(false);
                        quit_ = true;
                    } else if (do_it && action == 3) {
                        restart_console(stream_console_id_);
                    }
                } else {
                    stream_dialog_focus_ =
                        application::step_two_button_dialog_focus(stream_dialog_focus_, k, true);
                }
                break;
            }
            const int menu_count = application::stream_menu_row_count(stream_kind_cloud_);
            const auto *menu_rows = application::stream_menu_rows(stream_kind_cloud_);
            const int dock_base = menu_count;
            const int dock_last = dock_base + application::kStreamMenuDockCount - 1;
            if (k == UiAction::PageUp || k == UiAction::PageDown) {
                std::lock_guard<std::mutex> lock(m_);
                const int dir = k == UiAction::PageDown ? 1 : -1;
                switch_stream_menu_tab_locked(
                    (stream_menu_tab_ + dir + screens::guide_tab::kCount) % screens::guide_tab::kCount);
                mark_stream_dirty();
                break;
            }
            if (k == UiAction::Back || k == UiAction::Exit) {
                std::lock_guard<std::mutex> lock(m_);
                set_menu_open(false);
                refresh_input_live_locked();
                break;
            }
            if (stream_social_view_.tab_bar_focused) {
                std::lock_guard<std::mutex> lock(m_);
                if (k == UiAction::Left || k == UiAction::Right) {
                    const int next_tab = std::clamp(
                        stream_menu_tab_ + (k == UiAction::Right ? 1 : -1), 0,
                        screens::guide_tab::kCount - 1);
                    if (next_tab != stream_menu_tab_) switch_stream_menu_tab_locked(next_tab);
                } else if (k == UiAction::Down || k == UiAction::Confirm) {
                    stream_social_view_.tab_bar_focused = false;
                    if (stream_menu_tab_ == screens::guide_tab::kPrimary) menu_focus_ = 0;
                }
                mark_stream_dirty();
                break;
            }
            if (stream_menu_tab_ != screens::guide_tab::kPrimary) {
                std::lock_guard<std::mutex> lock(m_);
                const int total = static_cast<int>(
                    stream_menu_tab_ == screens::guide_tab::kAchievements
                        ? stream_social_view_.achievements.size()
                        : stream_social_view_.friends.size());
                const int visible = screens::guide_social_visible_rows(stream_menu_tab_, ui_.height(), true);
                if (k == UiAction::Up) {
                    if (stream_social_view_.scroll > 0)
                        stream_social_view_.scroll =
                            application::clamp_social_scroll(stream_social_view_.scroll - 1, total, visible);
                    else
                        stream_social_view_.tab_bar_focused = true;
                } else if (k == UiAction::Down) {
                    stream_social_view_.scroll =
                        application::clamp_social_scroll(stream_social_view_.scroll + 1, total, visible);
                } else if (k == UiAction::Right) {
                    set_menu_open(false);
                    refresh_input_live_locked();
                }
                mark_stream_dirty();
                break;
            }
            if (k == UiAction::Up) {
                if (menu_focus_ >= dock_base) {
                    menu_focus_ = menu_count - 1;
                } else if (menu_focus_ == 0) {
                    std::lock_guard<std::mutex> lock(m_);
                    stream_social_view_.tab_bar_focused = true;
                    mark_stream_dirty();
                } else {
                    menu_focus_ = std::max(0, menu_focus_ - 1);
                }
            } else if (k == UiAction::Down) {
                if (menu_focus_ < menu_count - 1) {
                    menu_focus_++;
                } else if (menu_focus_ == menu_count - 1) {
                    menu_focus_ = dock_base;
                }
            } else if (k == UiAction::Left && menu_focus_ >= dock_base) {
                if (menu_focus_ > dock_base) menu_focus_--;
            } else if (k == UiAction::Right) {
                if (menu_focus_ >= dock_base) {
                    if (menu_focus_ < dock_last) menu_focus_++;
                } else {
                    std::lock_guard<std::mutex> lock(m_);
                    set_menu_open(false);
                    refresh_input_live_locked();
                }
            } else if (k == UiAction::Confirm) {
                if (menu_focus_ >= dock_base && menu_focus_ <= dock_last) {
                    const int dock_idx = menu_focus_ - dock_base;
                    if (dock_idx == 0) {
                        {
                            std::lock_guard<std::mutex> lock(m_);
                            if (toasts_.empty()) {
                                toasts_.push("notifications", i18n::tr("No new notifications"),
                                             clock_.monotonic_ms(), 3000);
                            } else {
                                toasts_.clear();
                            }
                            set_menu_open(false);
                            refresh_input_live_locked();
                        }
                        sync_stream_toasts(false);
                        mark_stream_dirty();
                    } else if (dock_idx == 1) {
                        enter_pip_browse();
                        open_controllers();
                    } else if (dock_idx == 2) {
                        enter_pip_browse();
                        open_settings();
                    } else if (dock_idx == 3) {
                        stream_confirm_ = 1;
                        stream_dialog_focus_ = 1;
                    }
                } else if (menu_focus_ >= 0 && menu_focus_ < menu_count) {
                    using application::StreamMenuAction;
                    switch (menu_rows[menu_focus_].action) {
                        case StreamMenuAction::ResumeOrXboxHome: {
                            const bool send_xbox_home = !stream_kind_cloud_;
                            {
                                std::lock_guard<std::mutex> lock(m_);
                                set_menu_open(false);
                                refresh_input_live_locked();
                            }
                            if (send_xbox_home) {
                                set_pad(remote_pad_.tap(GamepadButton::kGuide, steady_now_us()));
                            }
                            break;
                        }
                        case StreamMenuAction::RestartStream:
                            restart_stream();
                            break;
                        case StreamMenuAction::EndSession:
                            stream_confirm_ = 1;
                            stream_dialog_focus_ = 1;
                            break;
                        case StreamMenuAction::BrowsePip:
                            enter_pip_browse();
                            break;
                        case StreamMenuAction::PerformanceOverlay:
                            settings_.hud = (settings_.hud + 1) % Settings::kHudModeCount;
                            settings_.save(storage_);
                            LOGI("main", "Performance overlay set to %s from stream menu",
                                 Settings::kHudModes[std::clamp(settings_.hud, 0, Settings::kHudModeCount - 1)]);
                            mark_stream_dirty();
                            break;
                        case StreamMenuAction::LocalCoop: {
                            settings_.local_coop = (settings_.local_coop + 1) % 2;
                            settings_.save(storage_);
                            LOGI("input",
                                 "Local co-op preference changed to %s during active stream; restart required to "
                                 "apply input mode",
                                 settings_.local_coop ? "on" : "off");
                            std::lock_guard<std::mutex> lock(m_);
                            toasts_.push("coop_restart",
                                         i18n::tr("Local co-op changed. Restart the session to apply the new "
                                                  "input mode."),
                                         clock_.monotonic_ms(), 10000);
                            shell_events_.fetch_or(shell_event::kCoop, std::memory_order_acq_rel);
                            break;
                        }
                        case StreamMenuAction::RestartConsole:
                            stream_confirm_ = 3;
                            stream_dialog_focus_ = 1;
                            break;
                        case StreamMenuAction::QuitApp:
                            stream_confirm_ = 2;
                            stream_dialog_focus_ = 1;
                            break;
                    }
                }
            }
            break;
        }
        case Screen::Error: {
            std::unique_lock<std::mutex> lock(m_);
            const bool has_alt = !err_alt_label_.empty();
            if (k == UiAction::Confirm) {
                auto action = has_alt && err_focus_ == 1 ? on_error_alt_ : on_error_ok_;
                lock.unlock();
                if (action) action();
            } else if (k == UiAction::Back || k == UiAction::Exit) {
                auto action = on_error_back_;
                lock.unlock();
                if (action) action();
            } else if (has_alt) {
                err_focus_ = application::step_two_button_dialog_focus(err_focus_, k, true);
            }
            break;
        }
    }
}

// While streaming: Exit opens the menu, other remote buttons drive the virtual gamepad.
void App::stream_key(const SDL_KeyboardEvent &k, bool down) {
    const int scancode = static_cast<int>(k.keysym.scancode);
    const int keycode = static_cast<int>(k.keysym.sym);
    if (down && platform_.is_stream_menu_key(scancode, keycode)) {
        LOGI("input", "Exit: stream menu");
        open_stream_menu();
        return;
    }
    uint16_t bit = platform_.map_stream_pad_key(scancode, keycode);
    if (!bit) {
        if (down && !k.repeat) LOGI("input", "Unmapped key scancode %d", k.keysym.scancode);
        return;
    }
    if (down && k.repeat) return;  // still held
    if (down) {
        set_pad(remote_pad_.key_down(bit));
    } else {
        set_pad(remote_pad_.key_up(bit));
    }
}

// Releases synthetic virtual taps whose short hold elapsed (called every tick while streaming).
void App::flush_releases() {
    if (!remote_pad_.pending()) return;
    const int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    uint16_t buttons = 0;
    if (remote_pad_.flush(now_us, buttons)) set_pad(buttons);
}

void App::set_pad(uint16_t buttons) {
    std::lock_guard<std::mutex> lock(m_);
    set_pad_locked(buttons);
}

// Caller holds m_: stream_ access is protected by the App mutex everywhere.
void App::set_pad_locked(uint16_t buttons) {
    if (buttons == pad_buttons_) return;
    pad_buttons_ = buttons;
    game_input_.set_remote_buttons(buttons);
}

void App::release_pad() {
    remote_pad_.clear();
    set_pad(0);
}

void App::release_pad_locked() {
    remote_pad_.clear();
    set_pad_locked(0);
}

// Home: reload the cloud title list and consoles quietly every 60 s.
void App::maybe_refresh() {
    uint32_t epoch = 0;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        if (!background_allowed_.load(std::memory_order_acquire) ||
            background_suspended_.load(std::memory_order_acquire) ||
            background_join_blocked_.load(std::memory_order_acquire))
            return;
        epoch = background_epoch_.load(std::memory_order_acquire);
    }
    int64_t now = clock_.monotonic_ms();
    if (!worker_.finished() || worker_.has_pending() || now - last_refresh_ms_ < 60000) return;
    last_refresh_ms_ = now;
    const bool region_refresh = region_refresh_pending_;
    region_refresh_pending_ = false;
    finish_worker();
    worker_.start([this, epoch, region_refresh] {
        http::CancelScope cancel_scope([this, epoch] {
            return startup_background_cancelled(epoch);
        });
        if (sign_in_.has_session() &&
            (region_refresh || (!sign_in_.cloud_available() && !sign_in_.cloud_region_unavailable()))) {
            (void)sign_in_.restore_session();
        }
        std::vector<Console> consoles;
        bool consoles_ok = false;
        auto fetch_consoles = [this, &consoles, &consoles_ok, epoch] {
            http::CancelScope thread_cancel([this, epoch] {
                return startup_background_cancelled(epoch);
            });
            if (startup_background_cancelled(epoch)) return;
            try {
                auto result = catalog_.consoles();
                if (result) {
                    consoles = *result;
                    consoles_ok = true;
                } else {
                    LOGW("main", "Console list refresh failed: %s", result.error().message_key.c_str());
                }
            } catch (const std::exception &e) {
                LOGW("main", "Console list refresh failed: %s", e.what());
            }
        };
#if !defined(__EMSCRIPTEN__)
        std::thread con(fetch_consoles);
        JoinGuard con_join(con);
#endif
        std::vector<Game> titles;
        std::string catalog_error;
        const bool cloud_available = sign_in_.cloud_available();
        const bool cloud_region_unavailable = sign_in_.cloud_region_unavailable();
        if (cloud_available) {
            try {
                auto loaded = catalog_.load_home(25);
                if (loaded) titles = *loaded;
                else catalog_error = loaded.error().message_key;
            } catch (const std::exception &e) {
                catalog_error = e.what();
            }
        } else {
            LOGI("main", "Cloud catalog refresh skipped; Cloud Gaming unavailable for this session");
        }
#if defined(__EMSCRIPTEN__)
        fetch_consoles();
#else
        con.join();
#endif
        const bool cancelled = startup_background_cancelled(epoch);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        application::apply_preview_identity(consoles);
#endif
        if (!cancelled && (catalog_error.empty() || consoles_ok || region_refresh)) {
            if (!catalog_error.empty())
                LOGW("main", "Cloud catalog refresh failed; keeping Remote Play consoles: %s", catalog_error.c_str());
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            std::lock_guard<std::mutex> lock(m_);
            if (!startup_background_cancelled(epoch) &&
                !application::session_is_active(session_activity_locked())) {
                if (screen_ == Screen::Home || screen_ == Screen::Consoles || screen_ == Screen::Settings) {
                    if (cloud_available && catalog_error.empty()) {
                        set_titles(titles);
                        toasts_.dismiss("cloud_unavailable");
                        cloud_unavailable_notice_shown_ = false;
                    } else if (screen_ == Screen::Home && !cloud_available) {
                        const bool had_cloud_titles = !all_titles_.empty();
                        set_titles(titles);  // titles is empty: drop stale cloud rows
                        if (application::should_show_cloud_unavailable_notice(
                                cloud_available, had_cloud_titles,
                                region_refresh ? false : cloud_unavailable_notice_shown_)) {
                            const char *msg = application::cloud_unavailable_notice_for_home(
                                cloud_available, cloud_region_unavailable, !titles.empty(), had_cloud_titles);
                            if (msg) {
                                toasts_.push("cloud_unavailable", i18n::tr(msg),
                                             clock_.monotonic_ms(), 10000);
                                cloud_unavailable_notice_shown_ = true;
                            }
                        }
                    } else if (region_refresh && sign_in_.cloud_region_unavailable()) {
                        set_titles({});
                        cloud_unavailable_notice_shown_ = false;
                    }
                    if (consoles_ok) set_consoles(consoles);
                    refresh_settings_rows();
                }
            }
        } else if (!cancelled) {
            LOGW("main", "Cloud catalog refresh failed: %s", catalog_error.c_str());
        }
        {
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            std::lock_guard<std::mutex> lock(m_);
            if (!startup_background_cancelled(epoch) &&
                !application::session_is_active(session_activity_locked()))
                wake_ui();
        }
    }, [this] { wake_ui(); });
}

void App::show_error(const std::string &title, const std::string &msg, const char *ok_label,
                     const char *alt_label) {
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_meta_.clear();
        err_title_ = title;
        err_msg_ = msg;
        err_ok_label_ = ok_label ? ok_label : "Try again";
        err_alt_label_ = alt_label ? alt_label : "";
        err_focus_ = 0;
        if (err_alt_label_.empty()) on_error_alt_ = nullptr;
        err_show_log_ = busy_show_log_ || run_error_show_log_;
        record_diagnostic_error_locked(last_diag_stage_ == "idle" ? "error" : last_diag_stage_,
                                       msg.empty() ? title : (title + ": " + msg));
        set_boot_target_screen_locked(Screen::Error);
        streaming_screen_.store(false, std::memory_order_release);
        refresh_input_live_locked();
    }
    wake_ui();
    if (diagnostics_) diagnostics_->record_event({"error", title, msg});
}

void App::set_failure_title(const std::string &title) {
    std::lock_guard<std::mutex> lock(m_);
    failure_title_ = title;
}

void App::set_busy(const std::string &title, const std::string &detail) {
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = title;
        busy_detail_ = detail;
        set_boot_target_screen_locked(Screen::Busy);
        streaming_screen_.store(false, std::memory_order_release);
    }
    wake_ui();
}

void App::finish_worker() { worker_.finish(); }

bool App::drain_before_exit() {
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    worker_.clear_pending();
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_join_blocked_.store(true, std::memory_order_release);
    }
    // Returning false keeps tick() running between frames so the browser event loop can still
    // deliver "loaded" for any pthread Worker a draining job spawned before it finishes.
    bool startup_drained = true;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            startup_drained = false;
        } else if (startup_bg_thread_.joinable()) {
            if (startup_bg_done_.load(std::memory_order_acquire)) {
                startup_bg_thread_.join();
                startup_bg_done_.store(true, std::memory_order_release);
            } else {
                startup_drained = false;
            }
        }
    }
    bool worker_drained = true;
    if (worker_.joinable()) {
        if (worker_.finished()) worker_.join_finished();
        else worker_drained = false;
    }
    return startup_drained && worker_drained;
}

void App::reap_finished_threads() {
    worker_.join_finished();
    bool startup_reaped = true;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            startup_reaped = false;
        } else if (startup_bg_thread_.joinable()) {
            if (startup_bg_done_.load(std::memory_order_acquire)) {
                startup_bg_thread_.join();
            } else {
                startup_reaped = false;
            }
        }
    }
    run_deferred_ui_transition_if_idle(worker_, startup_reaped);
}

}  // namespace xs::tv::app_detail
