#include "app/webos/app_webos.hpp"

#include "core/application/frame_policy.hpp"

namespace xs::webos::app_detail {
namespace {

constexpr int kUiWakeSignal = SIGUSR1;
constexpr int64_t kShellHousekeepingMs = 100;
constexpr auto kStreamStartHint = std::chrono::seconds(6);
constexpr auto kHudRefresh = std::chrono::milliseconds(400);
constexpr auto kLogRefresh = std::chrono::milliseconds(200);

void on_ui_wake_signal(int) {}

void install_ui_wake_signal() {
    struct sigaction sa {};
    sa.sa_handler = on_ui_wake_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(kUiWakeSignal, &sa, nullptr);
}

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

App::App(ports::AuthPort &auth, ports::ConsoleControlPort &console_control, application::SignInUseCase &sign_in, application::CatalogUseCase &catalog, application::SessionUseCase &session_use_case, StreamSessionAdapter &stream_adapter, ports::StoragePort &storage, ports::ClockPort &clock, ports::WindowPort &window, ports::HttpPort &http, ports::ArtworkPort &artwork, ports::MediaSinkPort &sink, ports::UpdatePort &update_port, ui::Ui &ui, diagnostics::LocalDiagnostics *diagnostics, VirtualInputSource *virtual_input, std::string platform_release, std::string current_version)
        : auth_(auth), console_control_(console_control), sign_in_(sign_in), catalog_(catalog),
          session_use_case_(session_use_case),
          stream_adapter_(stream_adapter), storage_(storage), clock_(clock), window_(window), http_(http),
          sink_(sink), update_port_(update_port), ui_(ui), diagnostics_(diagnostics),
          virtual_input_(virtual_input), platform_release_(std::move(platform_release)),
          current_version_(std::move(current_version)),
          art_(artwork, storage_.cache_path("titles.json"),
               g_modern_tv ? 48u * 1024u * 1024u : 20u * 1024u * 1024u) {
    ui_thread_ = pthread_self();
    ui_thread_id_ = std::this_thread::get_id();
    install_ui_wake_signal();
    // Prewarm the four face-button glyph textures outside the first controller input frame.
    ui_.glyph(ui::Glyph::Cross, 0, 0, 1, ui::Color{0, 0, 0, 0});
    ui_.glyph(ui::Glyph::Circle, 0, 0, 1, ui::Color{0, 0, 0, 0});
    ui_.glyph(ui::Glyph::Square, 0, 0, 1, ui::Color{0, 0, 0, 0});
    ui_.glyph(ui::Glyph::Triangle, 0, 0, 1, ui::Color{0, 0, 0, 0});
    sink_.set_wake_callback([this] { on_session_wake(); });
    if (diagnostics_) diagnostics_->set_wake_callback([this] { wake_ui(); });
    guide_thread_ = std::thread([this] { guide_timer_loop(); });
    settings_.load(storage_);
    auth_.set_preferred_region(settings_.region);
    last_refresh_ms_ = clock_.monotonic_ms();
    sync_controller_settings();
    apply_language();
    refresh_settings_rows();
    stream_adapter_.set_stream_observer([this](Stream *stream) { on_stream_created(stream); });
    art_.start();
    art_decode_stop_ = false;
    art_decode_thread_ = std::thread([this] { art_decode_loop(); });
}

App::~App() {
    shutdown();
    if (avatar_) SDL_DestroyTexture(avatar_);
    for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
    art_tex_.clear();
    art_.stop();
}
const char *App::screen_id(App::Screen s) {
    switch (s) {
        case Screen::SignIn: return "signin";
        case Screen::Busy: return "busy";
        case Screen::Home: return "home";
        case Screen::Library: return "library";
        case Screen::Consoles: return "consoles";
        case Screen::Settings: return "settings";
        case Screen::Pair: return "pair";
        case Screen::Streaming: return "streaming";
        case Screen::Error: return "error";
    }
    return "unknown";
}

void App::wake_ui() {
    mark_ui_dirty();
    // Signal first so a blocked SDL/Wayland wait wakes immediately; push the SDL user event
    // afterwards as the reliable queue wake when the signal cannot interrupt the wait.
    if (std::this_thread::get_id() != ui_thread_id_)
        (void)pthread_kill(ui_thread_, kUiWakeSignal);
    SDL_Event wake{};
    wake.type = SDL_USEREVENT;
    SDL_PushEvent(&wake);
}

void App::wake_ui_controller() {
    mark_ui_dirty();
    // Controller UI actions are read from the shell input queue, never the SDL queue. The shell
    // controller wake bound plus signal-first keeps latency bounded without a Wayland push.
    if (std::this_thread::get_id() != ui_thread_id_)
        (void)pthread_kill(ui_thread_, kUiWakeSignal);
}

void App::request_shell_event(uint32_t bits) {
    shell_events_.fetch_or(bits, std::memory_order_acq_rel);
    wake_ui();
}

void App::on_session_wake() { request_shell_event(shell_event::kSession); }

void App::note_guide_hold_input() {
    const uint8_t mask = physical_guide_mask_.load(std::memory_order_acquire);
    const int64_t now = steady_now_ms();
    bool triggered = false;
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        if (guide_stop_) return;
        triggered = guide_hold_.update(mask, now);
    }
    guide_cv_.notify_all();
    if (triggered && gameplay_input_active_.load(std::memory_order_acquire)) {
        shell_events_.fetch_or(shell_event::kOpenMenu, std::memory_order_acq_rel);
        wake_ui();
    }
}

void App::guide_timer_loop() {
    std::unique_lock<std::mutex> lock(guide_mutex_);
    auto next_due_locked = [this]() {
        int64_t due = guide_hold_.next_deadline_ms();
        auto consider = [&](int64_t at) {
            if (at >= 0 && (due < 0 || at < due)) due = at;
        };
        consider(remote_home_hold_.next_deadline_ms());
        consider(remote_guide_hold_.next_deadline_ms());
        return due;
    };
    for (;;) {
        if (guide_stop_) break;
        const int64_t due = next_due_locked();
        if (due < 0) {
            guide_cv_.wait(lock, [this, &next_due_locked] {
                return guide_stop_ || next_due_locked() >= 0;
            });
            continue;
        }
        const int64_t now = steady_now_ms();
        if (now < due) {
            guide_cv_.wait_for(lock, std::chrono::milliseconds(due - now));
            continue;
        }
        const uint8_t mask = physical_guide_mask_.load(std::memory_order_acquire);
        bool triggered = guide_hold_.update(mask, now);
        if (remote_home_hold_.update(remote_home_held_.load(std::memory_order_acquire), now)) triggered = true;
        if (remote_guide_hold_.update(remote_guide_held_.load(std::memory_order_acquire), now)) triggered = true;
        lock.unlock();
        if (triggered && gameplay_input_active_.load(std::memory_order_acquire)) {
            shell_events_.fetch_or(shell_event::kOpenMenu, std::memory_order_acq_rel);
            wake_ui();
        }
        lock.lock();
    }
}

void App::stop_guide_timer() {
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        guide_stop_ = true;
    }
    guide_cv_.notify_all();
    if (guide_thread_.joinable()) guide_thread_.join();
}

void App::open_stream_menu() {
    {
        std::lock_guard<std::mutex> lock(m_);
        release_pad_locked();
        menu_open_ = true;
        menu_focus_ = 0;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        refresh_input_live_locked();
    }
    mark_stream_dirty();
    mark_ui_dirty();
    LOGI("input", "Stream menu opened");
}

void App::reset_remote_holds() {
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        remote_home_hold_.reset();
        remote_guide_hold_.reset();
        remote_home_held_.store(false, std::memory_order_release);
        remote_guide_held_.store(false, std::memory_order_release);
        remote_home_armed_ = false;
    }
    guide_cv_.notify_all();
}

// TV remote Home: long-hold opens the stream menu while streaming (the guide timer thread
// fires it at the hold deadline); a short press keeps the TV's Home behavior by launching the
// webOS Home app, since the app claims the Home key.
void App::handle_remote_home_key(bool down, bool repeat) {
    if (down && repeat) return;
    const bool streaming = streaming_screen_.load(std::memory_order_acquire);
    const bool menu = menu_open_;
    bool fired = false;
    bool armed = false;
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        if (down) {
            remote_home_held_.store(true, std::memory_order_release);
            remote_home_armed_ = streaming && !menu;
            if (remote_home_armed_) remote_home_hold_.update(true, steady_now_ms());
        } else {
            remote_home_held_.store(false, std::memory_order_release);
            fired = remote_home_hold_.fired();
            armed = remote_home_armed_;
            remote_home_armed_ = false;
            remote_home_hold_.reset();
        }
    }
    guide_cv_.notify_all();
    if (down) return;
    if (fired) return;
    if (armed && streaming && menu_open_) return;
    if (app_backgrounded_) return;
    launch_webos_home();
}

// TV remote Guide: while streaming and the menu is closed a short press stays a virtual gamepad
// Guide tap and a long-hold opens the stream menu; on shell screens it stays the Menu action.
void App::handle_remote_guide_key(const SDL_KeyboardEvent &k, bool down) {
    const bool streaming = streaming_screen_.load(std::memory_order_acquire);
    if (streaming && !menu_open_) {
        if (down) {
            if (!k.repeat) {
                {
                    std::lock_guard<std::mutex> lock(guide_mutex_);
                    remote_guide_held_.store(true, std::memory_order_release);
                    remote_guide_hold_.update(true, steady_now_ms());
                }
                guide_cv_.notify_all();
            }
        } else {
            bool fired = false;
            {
                std::lock_guard<std::mutex> lock(guide_mutex_);
                remote_guide_held_.store(false, std::memory_order_release);
                fired = remote_guide_hold_.fired();
                remote_guide_hold_.reset();
            }
            guide_cv_.notify_all();
            if (fired) return;
        }
        stream_key(k, down);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(guide_mutex_);
        remote_guide_held_.store(false, std::memory_order_release);
        remote_guide_hold_.reset();
    }
    guide_cv_.notify_all();
    if (!down || k.repeat) return;
    if (streaming) return;  // stream menu open: Guide has no menu action
    clear_pointer_hover();
    if (last_input_pad_.exchange(false)) mark_ui_dirty();
    last_input_ps_ = false;
    on_key(UiAction::Menu);
}

void App::launch_webos_home() {
    LOGI("input", "Home key: opening webOS Home");
    webos::open_home_app();
}

bool App::shell_animating_locked(Screen s) const {
    switch (s) {
        case Screen::SignIn:
            // Spinner while requesting/confirming the code; a code + error is fully static.
            return signin_.error.empty() || signin_.code.empty();
        case Screen::Busy:
            return true;
        case Screen::Pair:
            return pair_state_.scanning || pair_state_.busy;
        case Screen::Settings:
            return update_dialog_ == screens::update_dialog::kChecking;
        default:
            return false;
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
    run([this] { job_home(); }, sign_in_.has_session() ? "Loading your profile" : "");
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
bool App::tick(double t) {
    if (quit_) return false;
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
                            rejected_.load() || (after_cancel_.load() && job_finished_.load());
        wait_inputs.controller_present = physical_pads_mask_.load(std::memory_order_acquire) != 0;
        wait_inputs.pending_input = shell_input_.has_ui_actions() ||
                                    (virtual_input_ && virtual_input_->pending() != 0);
        wait_inputs.release_remaining_ms =
            remote_pad_.pending() ? remote_pad_.release_remaining_ms(steady_now_us()) : -1;
        {
            std::lock_guard<std::mutex> lock(m_);
            wait_inputs.session_overlay = screen_ != Screen::Streaming && session_overlay_ && stream_ != nullptr;
            wait_inputs.animating = shell_animating_locked(screen_);
            wait_inputs.toast_remaining_ms = toast_remaining_ms_locked();
        }
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            if (!art_decode_out_.empty()) wait_inputs.animating = true;
        }
    }
    const int wait_ms = application::frame_wait_ms(wait_inputs);
    const bool toast_due = wait_inputs.toast_remaining_ms >= 0 && wait_inputs.toast_remaining_ms <= 1;
    SDL_Event e;
    const int wait_result = SDL_WaitEventTimeout(&e, wait_ms);
    t += std::chrono::duration<double>(std::chrono::steady_clock::now() - wait_started).count();
    if (wait_result > 0 && !handle_sdl_event(e)) return false;
    while (SDL_PollEvent(&e))
        if (!handle_sdl_event(e)) return false;
    if (quit_) return false;
    if (app_backgrounded_) return true;
    if (virtual_input_ && virtual_input_->pending() != 0) {
        std::vector<ports::InputEvent> events = virtual_input_->poll();
        for (const auto &ev : events) dispatch_virtual_input(ev);
        if (quit_) return false;
    }
    return application::service_frame_turn(
        [this] { return quit_.load(std::memory_order_acquire); },
        [this] {
            if (shell_input_.has_ui_actions()) drain_pad_ui();
        },
        [this, t, toast_due] {
            if (streaming_screen_.load(std::memory_order_acquire)) return process_streaming_frame(t);
            return process_shell_frame(t, toast_due);
        });
}

// Stream wait inputs are lock-free on the main thread: while pure gameplay is dormant the
// shell sleeps until an input/session event or a real release/overlay deadline.
void App::refresh_stream_wait(application::FrameWaitInputs &in) {
    const application::StreamShellOverlayState shell = stream_shell_state();
    in.backgrounded = app_backgrounded_;
    in.streaming = true;
    in.shell_active = stream_shell_active();
    in.stream_menu_open = menu_open_;
    in.controller_present = physical_pads_mask_.load(std::memory_order_acquire) != 0;
    in.pending_input = shell_input_.has_ui_actions() ||
                       (virtual_input_ && virtual_input_->pending() != 0);
    in.dirty = in.shell_active && (application::stream_shell_needs_wake(shell) || rejected_.load() ||
                                   (after_cancel_.load() && job_finished_.load()));
    in.release_remaining_ms =
        remote_pad_.pending() ? remote_pad_.release_remaining_ms(steady_now_us()) : -1;
    if (!menu_open_ && in.shell_active) {
        const auto now = std::chrono::steady_clock::now();
        if (settings_.hud != 0) {
            if (last_hud_.time_since_epoch().count() == 0 || now - last_hud_ > kHudRefresh)
                in.hud_remaining_ms = 0;
            else
                in.hud_remaining_ms = remaining_ms(last_hud_ + kHudRefresh, now);
        }
        if (settings_.logs != 0) {
            if (!drew_log_ || last_logs_.time_since_epoch().count() == 0 || now - last_logs_ > kLogRefresh)
                in.logs_remaining_ms = 0;
            else
                in.logs_remaining_ms = remaining_ms(last_logs_ + kLogRefresh, now);
        }
        int64_t hint_remaining = -1;
        const bool active_hint =
            stream_started_.time_since_epoch().count() != 0 && now - stream_started_ < kStreamStartHint;
        if (active_hint) {
            hint_remaining = remaining_ms(stream_started_ + kStreamStartHint, now);
        } else if (drew_stream_hint_) {
            hint_remaining = 0;
        }
        in.stream_hint_remaining_ms = hint_remaining;
        if (stream_idle_kick_ > 0) in.idle_warning_remaining_ms = application::kFrameWaitStreamMs;
        if (stream_toast_deadline_ms_ >= 0) {
            const int64_t remaining = stream_toast_deadline_ms_ - steady_now_ms();
            in.toast_remaining_ms = remaining > 0 ? remaining : 0;
        }
    }
}

application::StreamShellOverlayState App::stream_shell_state() const {
    application::StreamShellOverlayState state;
    state.shell_events_pending = shell_events_.load(std::memory_order_acquire) != 0;
    state.menu_open = menu_open_;
    state.stream_confirm = stream_confirm_ != 0;
    state.hud = settings_.hud != 0;
    state.logs = settings_.logs != 0;
    state.idle_warning = stream_idle_kick_ > 0;
    state.hint_active = drew_stream_hint_;
    state.toasts = !stream_toast_lines_.empty() || !drawn_toast_lines_.empty();
    state.pending_screenshot = pending_ui_screenshot_ != nullptr;
    state.dirty = stream_dirty_.load(std::memory_order_acquire);
    state.drew_transparent = drew_transparent_;
    return state;
}

bool App::stream_shell_active() const {
    if (!streaming_screen_.load(std::memory_order_acquire)) return true;
    if (stream_live_.load(std::memory_order_acquire) == nullptr) return true;
    return application::stream_shell_active(stream_shell_state());
}

bool App::process_streaming_frame(double t) {
    const uint32_t events = shell_events_.exchange(0, std::memory_order_acq_rel);
    if ((events & shell_event::kStreamStarted) && streaming_screen_.load(std::memory_order_acquire))
        ui_.release_cached_layer();
    if ((events & shell_event::kOpenMenu) && !menu_open_ && stream_live_.load() &&
        gameplay_input_active_.load(std::memory_order_acquire)) {
        open_stream_menu();
    }
    if (events & shell_event::kSession) service_stream_events();
    if (!streaming_screen_.load(std::memory_order_acquire)) return process_shell_frame(t, false);
    if (events & (shell_event::kCoop | shell_event::kStreamStarted))
        service_coop_notice((events & shell_event::kStreamStarted) != 0);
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
        const bool dirty =
            stream_dirty_.exchange(false, std::memory_order_acq_rel) || pending_ui_screenshot_;
        if (dirty) {
            stream_shell_draws_++;
            draw(Screen::Streaming, t);
        }
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    bool due = stream_dirty_.exchange(false, std::memory_order_acq_rel) || pending_ui_screenshot_ ||
               (!drew_transparent_ && stream_idle_kick_ == 0) ||
               stream_toast_lines_ != drawn_toast_lines_ || stream_idle_kick_ != drew_idle_;
    if (!due) {
        const bool active_hint =
            stream_started_.time_since_epoch().count() != 0 && now - stream_started_ < kStreamStartHint;
        if (drew_stream_hint_ != active_hint) due = true;
    }
    if (!due && settings_.hud != 0) {
        if (last_hud_.time_since_epoch().count() == 0 || now - last_hud_ > kHudRefresh) due = true;
    }
    if (!due && settings_.logs != 0) {
        if (!drew_log_ || last_logs_.time_since_epoch().count() == 0 || now - last_logs_ > kLogRefresh)
            due = true;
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
    if ((events & shell_event::kSession) && stream_live_.load()) service_stream_events();
    if ((events & (shell_event::kCoop | shell_event::kStreamStarted)) && stream_live_.load())
        service_coop_notice((events & shell_event::kStreamStarted) != 0);
    bool dirty = ui_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
                 rejected_.load() || (after_cancel_.load() && job_finished_.load());
    Screen screen = Screen::Busy;
    bool animating = false;
    bool pip_active = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        screen = screen_;
        animating = shell_animating_locked(screen_);
        pip_active = session_overlay_ && stream_ != nullptr;
    }
    bool art_pending = false;
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_pending = !art_decode_out_.empty();
    }
    if (screen == Screen::Streaming) {
        ui_.release_cached_layer();
        streaming_screen_.store(true, std::memory_order_release);
        return process_streaming_frame(t);
    }
    const bool housekeeping_due = last_shell_housekeeping_ms_ == 0 ||
                                  now_ms - last_shell_housekeeping_ms_ >= kShellHousekeepingMs;
    if (!dirty && !animating && !art_pending && !housekeeping_due && !toast_due && events == 0)
        return true;
    const bool bg_allowed = background_allowed_.load(std::memory_order_acquire);
    if (housekeeping_due) {
        last_shell_housekeeping_ms_ = now_ms;
        if (pip_active) service_stream_events();
        if (screen == Screen::Home && bg_allowed) maybe_refresh();
        if (bg_allowed) update_art();
        if (screen == Screen::Home && bg_allowed) maybe_auto_update_check();
    } else if ((art_pending || dirty) && bg_allowed) {
        update_art();
    }
    if (bg_allowed) poll_update_check();
    if (housekeeping_due || dirty || toast_due || events != 0) update_toast_clock();
    screen = current();
    if (screen == Screen::Streaming) {
        ui_.release_cached_layer();
        streaming_screen_.store(true, std::memory_order_release);
        return process_streaming_frame(t);
    }
    dirty = ui_dirty_.exchange(false, std::memory_order_acq_rel);
    const bool draw_now = dirty || animating || pending_ui_screenshot_ || rejected_.load() ||
                          (after_cancel_.load() && job_finished_.load());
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
    const bool live = !app_backgrounded_ && stream_ != nullptr && screen_ == Screen::Streaming && !menu_open_ &&
                      !session_overlay_;
    gameplay_input_active_.store(live, std::memory_order_release);
    const bool captured = !live;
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
        reset_remote_holds();
        {
            std::lock_guard<std::mutex> lock(m_);
            release_pad_locked();
            have_stream = stream_ != nullptr;
            if (stream_ && stream_->running() && !pip_paused_) {
                app_paused_stream_ = true;
                pause_session = true;
            }
            refresh_input_live_locked();
        }
        window_.set_gamepad_exclusive(false);
        cloudgame_on_ = false;
        ui_.release_cached_layer();
        if (pause_session) {
            sink_.set_background(true);
            session_use_case_.set_background(true);
        }
        refresh_background_gate();
        mark_ui_dirty();
        LOGI("main", "App entered background");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        resume_session_state = app_paused_stream_;
        app_paused_stream_ = false;
        have_stream = stream_ != nullptr;
        pip_live = stream_ && session_overlay_ && pip_live_ && !pip_paused_;
        refresh_input_live_locked();
    }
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
    refresh_background_gate();
    mark_ui_dirty();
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
        std::lock_guard<std::mutex> thread_lock(startup_bg_mutex_);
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

void App::request_refresh() { last_refresh_ms_ = clock_.monotonic_ms() - 60000; }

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

// Starts the raw-evdev multi-gamepad adapter (up to 4 pads for local co-op; webOS event-only pads).
void App::start_gamepads() {
    evdev_.start([this](int index, const GamepadState &raw, bool present, const std::string &name) {
        if (index < 0 || index >= 4) return;
        const bool ps = present && is_playstation_gamepad(name);
        const auto update = update_pad_input(index, raw, present, name, ps);
        const uint8_t bit = static_cast<uint8_t>(1u << index);
        const uint8_t old_pads = physical_pads_mask_.load(std::memory_order_acquire);
        const uint8_t new_pads = present ? static_cast<uint8_t>(old_pads | bit)
                                         : static_cast<uint8_t>(old_pads & ~bit);
        physical_pads_mask_.store(new_pads, std::memory_order_release);
        const uint8_t old_guide = physical_guide_mask_.load(std::memory_order_acquire);
        const bool guide = present && (raw.buttons & GamepadButton::kGuide) != 0;
        const uint8_t new_guide = guide ? static_cast<uint8_t>(old_guide | bit)
                                        : static_cast<uint8_t>(old_guide & ~bit);
        if (new_guide != old_guide) {
            physical_guide_mask_.store(new_guide, std::memory_order_release);
            note_guide_hold_input();
        }
        if (update.presence_changed) {
            LOGI("input", "Gamepad %d %s (%s)", index, present ? "connected" : "disconnected", name.c_str());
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
        if (present && (raw.buttons || raw.lx || raw.ly || raw.rx || raw.ry || raw.lt || raw.rt)) {
            const bool was_pad = last_input_pad_.exchange(true);
            const bool was_ps = last_input_ps_.exchange(ps);
            if (!was_pad || was_ps != ps) hint_changed = true;
        }
        if ((update.presence_changed || hint_changed) && update.ui_actions.empty()) wake_ui();
    });
}

void App::drain_pad_ui() {
    if (!shell_input_.has_ui_actions()) return;
    std::vector<UiAction> keys = shell_input_.take_ui_actions();
    if (!keys.empty()) clear_pointer_hover();
    for (UiAction k : keys) {
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_) continue;
        on_key(k);
    }
}

void App::shutdown() {
    evdev_.stop();
    stop_guide_timer();
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
        },
        [] {});
    update_port_.cancel();
    if (update_thread_.joinable()) update_thread_.join();
    stop_stream();
    stream_adapter_.shutdown_teardown();
    stream_adapter_.set_stream_observer({});
    sink_.set_wake_callback({});
    if (diagnostics_) diagnostics_->set_wake_callback({});
    stop_art_decoder();
}

bool App::handle_sdl_event(const SDL_Event &e) {
    if (e.type == SDL_QUIT) return false;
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
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_) return true;
        set_pointer_from_window(e.motion.x, e.motion.y, e.motion.windowID);
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_) return true;
        set_pointer_from_window(e.button.x, e.button.y, e.button.windowID);
        int hit = ui_.hit_at(pointer_x_, pointer_y_);
        if (hit) dispatch_pointer(hit);
        return true;
    }
    if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) return true;
    const bool down = e.type == SDL_KEYDOWN;
    if (e.key.keysym.scancode == SDL_SCANCODE_WEBOS_HOME) {
        handle_remote_home_key(down, e.key.repeat);
        return true;
    }
    if (e.key.keysym.scancode == SDL_SCANCODE_WEBOS_GUIDE) {
        handle_remote_guide_key(e.key, down);
        return true;
    }
    if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_) {
        stream_key(e.key, down);
        return true;
    }
    if (!down) return true;
    clear_pointer_hover();
    if (last_input_pad_.exchange(false)) mark_ui_dirty();
    last_input_ps_ = false;
    on_key(remote::classify(e.key));
    return true;
}

App::Screen App::current() {
    std::lock_guard<std::mutex> lock(m_);
    return screen_;
}

void App::set_screen(App::Screen s) {
    {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = s;
        streaming_screen_.store(s == Screen::Streaming, std::memory_order_release);
        normalize_shell_focus_locked();
    }
    if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
    wake_ui();
}

// Starts `job` on the worker thread (after the previous one), showing a busy screen titled
// `busy_title` unless it is empty.
void App::run(std::function<void()> job, const std::string &busy_title, bool stop_session, bool show_log) {
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] { finish_worker(); },
        [this] { end_background_join(); });
    if (stop_session) stop_stream();  // a failed attempt may have left a session open
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = false;
        busy_show_log_ = show_log;
        if (!busy_title.empty()) {
            busy_title_ = busy_title;
            busy_detail_.clear();
            screen_ = Screen::Busy;
            streaming_screen_.store(false, std::memory_order_release);
        }
    }
    job_finished_ = false;
    if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
    wake_ui();
    worker_ = std::thread([this, job = std::move(job)] {
        http::CancelScope cancel_scope([this] { return cancel_.load(std::memory_order_acquire); });
        try {
            job();
        } catch (const Stream::Cancelled &) {
            LOGI("main", "Connection cancelled");
        } catch (const std::exception &e) {
            LOGE("main", "%s", e.what());
            std::string title;
            {
                std::lock_guard<std::mutex> lock(m_);
                title = failure_title_;
            }
            show_error(title, e.what());
        }
        job_finished_ = true;
        wake_ui();
    });
}

void App::on_key(UiAction k) {
    mark_ui_dirty();
    if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
    switch (current()) {
        case Screen::SignIn:
            if (k == UiAction::Back || k == UiAction::Exit) quit_ = true;
            break;
        case Screen::Busy:
            if (k == UiAction::Back || k == UiAction::Exit) {
                std::lock_guard<std::mutex> lock(m_);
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
        case Screen::Settings:
            settings_key(k);
            break;
        case Screen::Pair:
            pair_key(k == UiAction::Menu ? UiAction::Back : k);
            break;
        case Screen::Streaming: {  // only reached with the in-stream menu open
            if (stream_confirm_ != 0) {
                if (k == UiAction::Left || k == UiAction::Right) stream_dialog_focus_ ^= 1;
                else if (k == UiAction::Back || k == UiAction::Exit) {
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                } else if (k == UiAction::Confirm) {
                    int action = stream_confirm_;
                    bool do_it = stream_dialog_focus_ == 0;
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                    if (do_it && action == 1) {
                        menu_open_ = false;
                        stop_stream();
                        set_screen(Screen::Home);
                        request_refresh();
                        last_stats_ = std::chrono::steady_clock::now();
                    } else if (do_it && action == 2) {
                        menu_open_ = false;
                        quit_ = true;
                    } else if (do_it && action == 3) {
                        restart_console(stream_console_id_);
                    }
                }
                break;
            }
            const int menu_count = stream_kind_cloud_ ? 7 : 8;
            const int quit_index = stream_kind_cloud_ ? 6 : 7;
            const int restart_index = stream_kind_cloud_ ? -1 : 6;
            if (k == UiAction::Up) menu_focus_ = std::max(0, menu_focus_ - 1);
            else if (k == UiAction::Down) menu_focus_ = std::min(menu_count - 1, menu_focus_ + 1);
            else if (k == UiAction::Back || k == UiAction::Exit) {
                std::lock_guard<std::mutex> lock(m_);
                menu_open_ = false;
                refresh_input_live_locked();
            } else if (k == UiAction::Confirm) {
                if (menu_focus_ == 0) {
                    std::lock_guard<std::mutex> lock(m_);
                    menu_open_ = false;
                    refresh_input_live_locked();
                } else if (menu_focus_ == 1) {
                    enter_pip_browse();
                } else if (menu_focus_ == 2) {
                    settings_.hud ^= 1;
                    settings_.save(storage_);
                    hud_lines_.clear();
                    drawn_hud_lines_.clear();
                    last_hud_ = {};
                } else if (menu_focus_ == 3) {
                    settings_.logs ^= 1;
                    settings_.save(storage_);
                    drawn_log_lines_.clear();
                    drew_log_ = false;
                } else if (menu_focus_ == 4) {
                    settings_.local_coop = (settings_.local_coop + 1) % 2;
                    settings_.save(storage_);
                    LOGI("input",
                         "Local co-op preference changed to %s during active stream; restart required to apply "
                         "input mode",
                         settings_.local_coop ? "on" : "off");
                    std::lock_guard<std::mutex> lock(m_);
                    toasts_.push("coop_restart",
                                 i18n::tr("Local co-op changed. Restart the session to apply the new input mode."),
                                 clock_.monotonic_ms(), 10000);
                    shell_events_.fetch_or(shell_event::kCoop, std::memory_order_acq_rel);
                } else if (menu_focus_ == 5) {
                    stream_confirm_ = 1;
                    stream_dialog_focus_ = 1;
                } else if (menu_focus_ == restart_index) {
                    stream_confirm_ = 3;
                    stream_dialog_focus_ = 1;
                } else if (menu_focus_ == quit_index) {
                    stream_confirm_ = 2;
                    stream_dialog_focus_ = 1;
                }
            }
            break;
        }
        case Screen::Error:
            if (k == UiAction::Confirm && on_error_ok_) on_error_ok_();
            else if ((k == UiAction::Back || k == UiAction::Exit) && on_error_back_) on_error_back_();
            break;
    }
}

// While streaming: Exit opens the menu, other remote buttons drive the virtual gamepad.
void App::stream_key(const SDL_KeyboardEvent &k, bool down) {
    if (down && k.keysym.scancode == SDL_SCANCODE_WEBOS_EXIT) {
        LOGI("input", "Exit: stream menu");
        open_stream_menu();
        return;
    }
    uint16_t bit = remote::pad_button(k.keysym.scancode);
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
    if (!job_finished_ || now - last_refresh_ms_ < 60000) return;
    last_refresh_ms_ = now;
    finish_worker();
    job_finished_ = false;
    worker_ = std::thread([this, epoch] {
        http::CancelScope cancel_scope([this, epoch] {
            return startup_background_cancelled(epoch);
        });
        std::vector<Console> consoles;
        std::thread con([this, &consoles, epoch] {
            http::CancelScope thread_cancel([this, epoch] {
                return startup_background_cancelled(epoch);
            });
            if (startup_background_cancelled(epoch)) return;
            try {
                auto result = catalog_.consoles();
                if (result) consoles = *result;
                else LOGW("main", "Console list refresh failed: %s", result.error().message_key.c_str());
            } catch (const std::exception &e) {
                LOGW("main", "Console list refresh failed: %s", e.what());
            }
        });
        JoinGuard con_join(con);
        std::vector<Game> titles;
        std::string catalog_error;
        try {
            auto loaded = catalog_.load_with_recent(CatalogOffering::GamePass, 25);
            if (loaded) titles = *loaded;
            else catalog_error = loaded.error().message_key;
        } catch (const std::exception &e) {
            catalog_error = e.what();
        }
        con.join();
        const bool cancelled = startup_background_cancelled(epoch);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        application::apply_preview_identity(consoles);
#endif
        if (!cancelled && catalog_error.empty()) {
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            std::lock_guard<std::mutex> lock(m_);
            if (!startup_background_cancelled(epoch) &&
                !application::session_is_active(session_activity_locked())) {
                if (screen_ == Screen::Home) {
                    set_titles(titles);
                    set_consoles(consoles);
                }
            }
        } else if (!cancelled) {
            LOGW("main", "Cloud catalog refresh failed: %s", catalog_error.c_str());
        }
        job_finished_ = true;
        {
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            std::lock_guard<std::mutex> lock(m_);
            if (!startup_background_cancelled(epoch) &&
                !application::session_is_active(session_activity_locked()))
                wake_ui();
        }
    });
}

void App::show_error(const std::string &title, const std::string &msg, const char *ok_label) {
    {
        std::lock_guard<std::mutex> lock(m_);
        err_title_ = title;
        err_msg_ = msg;
        err_ok_label_ = ok_label ? ok_label : "Try again";
        err_show_log_ = busy_show_log_;
        screen_ = Screen::Error;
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
        screen_ = Screen::Busy;
        streaming_screen_.store(false, std::memory_order_release);
    }
    wake_ui();
}

void App::finish_worker() {
    if (worker_.joinable()) worker_.join();
}

}  // namespace xs::webos::app_detail
