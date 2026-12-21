#include "app/webos/app_webos.hpp"

#include "core/application/frame_policy.hpp"

namespace xs::webos::app_detail {
namespace {

constexpr int kUiWakeSignal = SIGUSR1;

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
    SDL_Event wake{};
    wake.type = SDL_USEREVENT;
    SDL_PushEvent(&wake);
    // SDL's Wayland wakeup relies on a compositor sync roundtrip; signal the UI thread so
    // cross-thread input interrupts the wait immediately even when that roundtrip stalls.
    if (std::this_thread::get_id() != ui_thread_id_)
        (void)pthread_kill(ui_thread_, kUiWakeSignal);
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

// One pass of the main loop: input, stream housekeeping, drawing. False when the app should exit.
bool App::tick(double t) {
    if (diagnostics_) diagnostics_->poll();
    const Screen screen_before_wait = current();
    const bool streaming_before_wait = screen_before_wait == Screen::Streaming;
    if (streaming_before_wait != cloudgame_on_) {
        window_.set_gamepad_exclusive(streaming_before_wait);
        cloudgame_on_ = streaming_before_wait;
    }
    const auto wait_started = std::chrono::steady_clock::now();
    application::FrameWaitInputs wait_inputs;
    wait_inputs.backgrounded = app_backgrounded_;
    wait_inputs.dirty = ui_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
                        rejected_.load() || (after_cancel_.load() && job_finished_.load());
    wait_inputs.streaming = streaming_before_wait;
    wait_inputs.pending_input = input_router_.has_ui_actions() ||
                                (virtual_input_ && virtual_input_->pending() != 0);
    wait_inputs.release_remaining_ms =
        remote_pad_.pending() ? remote_pad_.release_remaining_ms(steady_now_us()) : -1;
    {
        std::lock_guard<std::mutex> lock(m_);
        wait_inputs.stream_menu_open = screen_ == Screen::Streaming && menu_open_;
        wait_inputs.session_overlay = screen_ != Screen::Streaming && session_overlay_ && stream_ != nullptr;
        wait_inputs.animating = shell_animating_locked(screen_);
        wait_inputs.toast_remaining_ms = toast_remaining_ms_locked();
    }
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        if (!art_decode_out_.empty()) wait_inputs.animating = true;
    }
    SDL_Event e;
    const int wait_result = SDL_WaitEventTimeout(&e, application::frame_wait_ms(wait_inputs));
    t += std::chrono::duration<double>(std::chrono::steady_clock::now() - wait_started).count();
    if (wait_result > 0 && !handle_sdl_event(e)) return false;
    while (SDL_PollEvent(&e))
        if (!handle_sdl_event(e)) return false;
    if (quit_) return false;
    if (app_backgrounded_) return true;
    if (virtual_input_) {
        std::vector<ports::InputEvent> events = virtual_input_->poll();
        for (const auto &ev : events) dispatch_virtual_input(ev);
        if (quit_) return false;
    }
    drain_pad_ui();
    if (session_overlay_ && stream_ && !pip_paused_ && sink_.take_pip_failure()) {
        pip_paused_ = true;
        pip_live_ = false;
        sink_.set_background(true);
        session_use_case_.set_background(true);
        mark_ui_dirty();
        LOGW("main", "NDL video plane cannot resize; pausing stream while browsing");
    }
    const Screen in_stream_screen = current();
    bool in_stream = in_stream_screen == Screen::Streaming;
    bool over_session = !in_stream && session_overlay_ && stream_;
    if (in_stream || over_session) {
        if (in_stream) flush_releases();
        watch_stream();
        if (stream_) check_coop_notice();
        if (in_stream && current() == Screen::Streaming) maybe_controller_menu();
    }
    if (current() == Screen::Home) maybe_refresh();
    poll_update_check();
    if (current() == Screen::Home) maybe_auto_update_check();
    update_toast_clock();
    if (current() != Screen::Streaming) update_art();
    refresh_input_live();
    Screen screen = Screen::Busy;
    bool animating = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        screen = screen_;
        animating = shell_animating_locked(screen);
    }
    if (screen == Screen::Streaming) ui_.release_cached_layer();
    const bool dirty = ui_dirty_.exchange(false, std::memory_order_acq_rel);
    const bool draw_now = screen == Screen::Streaming || dirty || animating || pending_ui_screenshot_ ||
                          rejected_.load() || (after_cancel_.load() && job_finished_.load());
    if (draw_now) draw(screen, t);
    if (diagnostics_) {
        Screen cur = current();
        std::string sid = screen_id(cur);
        if (sid != last_diag_screen_) {
            last_diag_screen_ = sid;
            diagnostics_->record_event({"screen", sid, ""});
        }
    }
    return true;
}

// Caller holds m_: gameplay owns live input; menus, overlays and paused PiP forward neutral
// snapshots while the router retains the physical state for immediate resume.
void App::refresh_input_live_locked() {
    const bool live = !app_backgrounded_ && stream_ != nullptr && screen_ == Screen::Streaming && !menu_open_ &&
                      !session_overlay_;
    input_router_.set_live(live);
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
    }
    if (stream) {
        input_router_.set_stream_sink([stream](const GamepadState pads[4], uint8_t mask) {
            stream->set_input_state(pads, mask);
        });
    } else {
        input_router_.set_stream_sink({});
    }
    refresh_input_live();
    wake_ui();
}

void App::request_refresh() { last_refresh_ms_ = clock_.monotonic_ms() - 60000; }

// Starts the raw-evdev multi-gamepad adapter (up to 4 pads for local co-op; webOS event-only pads).
void App::start_gamepads() {
    evdev_.start([this](int index, const GamepadState &raw, bool present, const std::string &name) {
        if (index < 0 || index >= 4) return;
        const bool ps = present && is_playstation_gamepad(name);
        const auto update = input_router_.update_pad(index, raw, present, name, ps);
        if (update.presence_changed) {
            LOGI("input", "Gamepad %d %s (%s)", index, present ? "connected" : "disconnected", name.c_str());
        }
        bool wake = !update.ui_actions.empty() || update.presence_changed;
        if (present && (raw.buttons || raw.lx || raw.ly || raw.rx || raw.ry || raw.lt || raw.rt)) {
            const bool was_pad = last_input_pad_.exchange(true);
            const bool was_ps = last_input_ps_.exchange(ps);
            if (!was_pad || was_ps != ps) wake = true;
        }
        if (wake) {
            // evdev callbacks run off the main thread; wake SDL_WaitEventTimeout so menu,
            // pointer hints and presence changes are processed on the next vsync.
            wake_ui();
        }
    });
}

void App::drain_pad_ui() {
    std::vector<UiAction> keys = input_router_.take_ui_actions();
    if (!keys.empty()) clear_pointer_hover();
    for (UiAction k : keys) {
        if (current() == Screen::Streaming && !menu_open_) continue;
        on_key(k);
    }
}

void App::shutdown() {
    evdev_.stop();
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    finish_worker();
    stop_startup_background();
    update_port_.cancel();
    if (update_thread_.joinable()) update_thread_.join();
    stop_stream();
    stream_adapter_.set_stream_observer({});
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
        set_pointer_from_window(e.motion.x, e.motion.y, e.motion.windowID);
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
        set_pointer_from_window(e.button.x, e.button.y, e.button.windowID);
        int hit = ui_.hit_at(pointer_x_, pointer_y_);
        if (hit) dispatch_pointer(hit);
        return true;
    }
    if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) return true;
    if (current() == Screen::Streaming && !menu_open_) {
        stream_key(e.key, e.type == SDL_KEYDOWN);
        return true;
    }
    if (e.type != SDL_KEYDOWN) return true;
    clear_pointer_hover();
    if (last_input_pad_.exchange(false)) mark_ui_dirty();
    last_input_ps_ = false;
    LOGI("input", "Key scancode %d", e.key.keysym.scancode);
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
        normalize_shell_focus_locked();
    }
    wake_ui();
}

// Starts `job` on the worker thread (after the previous one), showing a busy screen titled
// `busy_title` unless it is empty.
void App::run(std::function<void()> job, const std::string &busy_title, bool stop_session, bool show_log) {
    finish_worker();
    if (stop_session) stop_stream();  // a failed attempt may have left a session open
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = false;
        busy_show_log_ = show_log;
        if (!busy_title.empty()) {
            busy_title_ = busy_title;
            busy_detail_.clear();
            screen_ = Screen::Busy;
        }
    }
    job_finished_ = false;
    wake_ui();
    worker_ = std::thread([this, job = std::move(job)] {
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
        release_pad();
        std::lock_guard<std::mutex> lock(m_);
        menu_open_ = true;
        menu_focus_ = 0;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        refresh_input_live_locked();
        mark_ui_dirty();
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
    LOGD("input", "gamepad buttons 0x%04x", buttons);
    input_router_.set_remote_buttons(buttons);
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
    int64_t now = clock_.monotonic_ms();
    if (!job_finished_ || now - last_refresh_ms_ < 60000) return;
    last_refresh_ms_ = now;
    finish_worker();
    job_finished_ = false;
    worker_ = std::thread([this] {
        std::vector<Console> consoles;
        std::thread con([this, &consoles] {
            try {
                auto result = catalog_.consoles();
                if (result) consoles = *result;
                else LOGW("main", "Console list refresh failed: %s", result.error().message_key.c_str());
            } catch (const std::exception &e) {
                LOGW("main", "Console list refresh failed: %s", e.what());
            }
        });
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
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        application::apply_preview_identity(consoles);
#endif
        if (catalog_error.empty()) {
            std::lock_guard<std::mutex> lock(m_);
            if (screen_ == Screen::Home) {
                set_titles(titles);
                set_consoles(consoles);
            }
        } else {
            LOGW("main", "Cloud catalog refresh failed: %s", catalog_error.c_str());
        }
        job_finished_ = true;
        wake_ui();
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
    }
    wake_ui();
}

void App::finish_worker() {
    if (worker_.joinable()) worker_.join();
}

}  // namespace xs::webos::app_detail
