#include "app/webos/app_webos.hpp"

namespace xs::webos::app_detail {

App::App(ports::AuthPort &auth, ports::ConsoleControlPort &console_control, application::SignInUseCase &sign_in, application::CatalogUseCase &catalog, application::SessionUseCase &session_use_case, StreamSessionAdapter &stream_adapter, ports::StoragePort &storage, ports::ClockPort &clock, ports::WindowPort &window, ports::HttpPort &http, ports::ArtworkPort &artwork, ports::MediaSinkPort &sink, ports::UpdatePort &update_port, ui::Ui &ui, diagnostics::LocalDiagnostics *diagnostics, VirtualInputSource *virtual_input, std::string platform_release, std::string current_version)
        : auth_(auth), console_control_(console_control), sign_in_(sign_in), catalog_(catalog),
          session_use_case_(session_use_case),
          stream_adapter_(stream_adapter), storage_(storage), clock_(clock), window_(window), http_(http),
          sink_(sink), update_port_(update_port), ui_(ui), diagnostics_(diagnostics),
          virtual_input_(virtual_input), platform_release_(std::move(platform_release)),
          current_version_(std::move(current_version)),
          art_(artwork, storage_.cache_path("titles.json"),
               g_modern_tv ? 48u * 1024u * 1024u : 20u * 1024u * 1024u) {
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
}

// One pass of the main loop: input, stream housekeeping, drawing. False when the app should exit.
bool App::tick(double t) {
    if (diagnostics_) diagnostics_->poll();
    bool streaming_screen = current() == Screen::Streaming;
    if (streaming_screen != cloudgame_on_) {
        window_.set_gamepad_exclusive(streaming_screen);
        cloudgame_on_ = streaming_screen;
    }
    const auto wait_started = std::chrono::steady_clock::now();
    const bool menu_overlay = streaming_screen && menu_open_;
    const bool fast_tick = !app_backgrounded_ &&
                           ((streaming_screen && !menu_overlay) || pending_release_ ||
                            (virtual_input_ && virtual_input_->pending() != 0));
    const int wait_ms = app_backgrounded_ ? 100 : (fast_tick ? 4 : 16);
    SDL_Event e;
    const int wait_result = SDL_WaitEventTimeout(&e, wait_ms);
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
        LOGW("main", "NDL video plane cannot resize; pausing stream while browsing");
    }
    bool in_stream = current() == Screen::Streaming;
    bool over_session = !in_stream && session_overlay_ && stream_;
    if (in_stream || over_session) {
        if (in_stream) flush_releases();
        watch_stream();
        if (in_stream && current() == Screen::Streaming) maybe_controller_menu();
    }
    if (current() == Screen::Home) maybe_refresh();
    poll_update_check();
    if (current() == Screen::Home) maybe_auto_update_check();
    update_toast_clock();
    if (current() != Screen::Streaming) update_art();
    refresh_input_live();
    draw(current(), t);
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
        if (pause_session) {
            sink_.set_background(true);
            session_use_case_.set_background(true);
        }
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
        if (!update.ui_actions.empty()) {
            // evdev callbacks run off the main thread; wake SDL_WaitEventTimeout so menu
            // navigation is processed on the next vsync instead of waiting for a poll tick.
            SDL_Event wake{};
            wake.type = SDL_USEREVENT;
            SDL_PushEvent(&wake);
        }
        if (present && (raw.buttons || raw.lx || raw.ly || raw.rx || raw.ry || raw.lt || raw.rt)) {
            last_input_pad_.store(true);
            last_input_ps_.store(ps);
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
    last_input_pad_ = false;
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
    std::lock_guard<std::mutex> lock(m_);
    screen_ = s;
    normalize_shell_focus_locked();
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
    });
}

void App::on_key(UiAction k) {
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
            const int menu_count = stream_kind_cloud_ ? 6 : 7;
            const int quit_index = stream_kind_cloud_ ? 5 : 6;
            const int restart_index = stream_kind_cloud_ ? -1 : 5;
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
        return;
    }
    uint16_t bit = remote::pad_button(k.keysym.scancode);
    if (!bit) {
        if (down && !k.repeat) LOGI("input", "Unmapped key scancode %d", k.keysym.scancode);
        return;
    }
    if (down && k.repeat) return;  // still held
    auto now = std::chrono::steady_clock::now();
    if (down) {
        begin_stream_pad_button(bit);
    } else if (now - pressed_at_[__builtin_ctz(bit)] < kMinHold) {
        pending_release_ |= bit;  // released too quickly for the console to notice: hold a bit longer
    } else {
        set_pad(pad_buttons_ & ~bit);
    }
}

// A deferred release can still be holding this bit when the next rapid tap arrives; send the
// release edge before the new press so repeated taps are not merged into one hold.
void App::begin_stream_pad_button(uint16_t bit) {
    const bool release_pending = (pending_release_ & bit) != 0;
    pending_release_ &= static_cast<uint16_t>(~bit);
    pressed_at_[__builtin_ctz(bit)] = std::chrono::steady_clock::now();
    if (release_pending) set_pad(static_cast<uint16_t>(pad_buttons_ & ~bit));
    set_pad(static_cast<uint16_t>(pad_buttons_ | bit));
}

// Releases buttons whose minimum hold time has passed (called every tick while streaming).
void App::flush_releases() {
    if (!pending_release_) return;
    auto now = std::chrono::steady_clock::now();
    uint16_t buttons = pad_buttons_;
    for (int b = 0; b < 16; b++)
        if ((pending_release_ & (1u << b)) && now - pressed_at_[b] >= kMinHold) {
            buttons &= ~(1u << b);
            pending_release_ &= ~(1u << b);
        }
    set_pad(buttons);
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
    pending_release_ = 0;
    set_pad(0);
}

void App::release_pad_locked() {
    pending_release_ = 0;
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
    if (diagnostics_) diagnostics_->record_event({"error", title, msg});
}

void App::set_failure_title(const std::string &title) {
    std::lock_guard<std::mutex> lock(m_);
    failure_title_ = title;
}

void App::set_busy(const std::string &title, const std::string &detail) {
    std::lock_guard<std::mutex> lock(m_);
    busy_title_ = title;
    busy_detail_ = detail;
    screen_ = Screen::Busy;
}

void App::finish_worker() {
    if (worker_.joinable()) worker_.join();
}

}  // namespace xs::webos::app_detail
