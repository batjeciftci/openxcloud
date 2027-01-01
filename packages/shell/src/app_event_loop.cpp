#include "tv_app.hpp"
#include "app_clock_internal.hpp"
#include "application/frame_policy.hpp"

namespace xs::tv::app_detail {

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
    const bool want_exclusive = streaming_at_top && !app_backgrounded_.load(std::memory_order_acquire);
    if (want_exclusive != cloudgame_on_) {
        window_.set_gamepad_exclusive(want_exclusive);
        cloudgame_on_ = want_exclusive;
        if (streaming_change_cb_) streaming_change_cb_(want_exclusive);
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
            const bool pip_live_active = pip_visible_locked(screen_) && pip_live_ && !pip_paused_;
            wait_inputs.video_frame_dirty =
                pip_live_active && video_frame_dirty_.load(std::memory_order_acquire);
            wait_inputs.animating = shell_animating_locked(screen_, t);
            wait_inputs.toast_remaining_ms = toast_remaining_ms_locked();
            wait_inputs.reconnect_remaining_ms = reconnect_.backoff_remaining_ms(clock_.monotonic_ms());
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
    auto is_gamepad_sdl_event = [](uint32_t type) {
        switch (type) {
            case SDL_JOYAXISMOTION:
            case SDL_JOYBALLMOTION:
            case SDL_JOYHATMOTION:
            case SDL_JOYBUTTONDOWN:
            case SDL_JOYBUTTONUP:
            case SDL_JOYDEVICEADDED:
            case SDL_JOYDEVICEREMOVED:
            case SDL_CONTROLLERAXISMOTION:
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP:
            case SDL_CONTROLLERDEVICEADDED:
            case SDL_CONTROLLERDEVICEREMOVED:
            case SDL_CONTROLLERDEVICEREMAPPED:
                return true;
            default:
                return false;
        }
    };
    bool saw_gamepad_sdl_event = false;
    if (wait_result > 0) {
        if (is_gamepad_sdl_event(e.type)) saw_gamepad_sdl_event = true;
        if (!handle_sdl_event(e)) quit_ = true;
    }
    while (SDL_PollEvent(&e)) {
        if (is_gamepad_sdl_event(e.type)) saw_gamepad_sdl_event = true;
        if (!handle_sdl_event(e)) quit_ = true;
    }
    // During streaming or Cast Controller, forward freshly-drained physical BT/USB gamepad
    // events before draw()/SDL_RenderPresent() can block behind VSync.
    if (saw_gamepad_sdl_event &&
        (streaming_at_top || google_cast_controller_active_.load(std::memory_order_acquire))) {
        gamepads_.poll();
    }
    ui_wake_pending_.store(false, std::memory_order_release);
    if (quit_) return !drain_before_exit();
    poll_signin_browser_launch();
    poll_browser_launch();
    if (app_backgrounded_.load(std::memory_order_acquire)) {
        const uint32_t bg_events = shell_events_.load(std::memory_order_acquire);
        if ((bg_events & shell_event::kSession) != 0) {
            bool has_published = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                has_published = (streaming_screen_.load(std::memory_order_acquire) || session_overlay_) &&
                                stream_ != nullptr;
            }
            if (has_published) {
                shell_events_.fetch_and(~shell_event::kSession, std::memory_order_acq_rel);
                service_stream_events();
            }
        }
        if ((bg_events & shell_event::kStreamStarted) != 0) {
            shell_events_.fetch_and(~shell_event::kStreamStarted, std::memory_order_acq_rel);
            sync_stream_keep_alive();
        }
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
    in.video_frame_dirty = video_frame_dirty_.load(std::memory_order_acquire);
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
    state.video_frame_dirty = video_frame_dirty_.load(std::memory_order_acquire);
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
    if (events & shell_event::kSession) service_stream_events();
    if (!streaming_screen_.load(std::memory_order_acquire)) return process_shell_frame(t, false);
    if ((events & shell_event::kStreamStarted) && streaming_screen_.load(std::memory_order_acquire)) {
        ui_.release_cached_layer();
        sync_stream_keep_alive();
    }
    if ((events & shell_event::kOpenMenu) && !menu_open_ &&
        !cast_modal_open_atomic_.load(std::memory_order_acquire) && stream_live_.load() &&
        gameplay_input_active_.load(std::memory_order_acquire)) {
        open_stream_menu();
    }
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
                           video_frame_dirty_.load(std::memory_order_acquire) ||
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
               stream_overlay_dirty_.load(std::memory_order_acquire) ||
               video_frame_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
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
        if (events & shell_event::kStreamStarted) sync_stream_keep_alive();
        service_coop_notice((events & shell_event::kStreamStarted) != 0);
        service_stream_pad_watch();
    }
    service_auto_reconnect();
    if (preflight_auto_resume_.exchange(false, std::memory_order_acq_rel)) {
        resume_preflight_launch();
    }
    if (last_pad_activity_.exchange(false, std::memory_order_acq_rel)) {
        const uint16_t btns = last_pad_pressed_buttons_.exchange(0, std::memory_order_acq_rel);
        if (btns != 0) set_touch_input_mode(false);
        const int slot = last_pad_pressed_slot_.load(std::memory_order_acquire);
        const bool ps = slot >= 0 && active_input_snapshot().playstation[static_cast<size_t>(slot)];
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
    step_scroll_momentum(static_cast<double>(steady_now_us()) / 1000000.0);
    bool dirty = ui_dirty_.load(std::memory_order_acquire) || pending_ui_screenshot_ ||
                 rejected_.load() || (after_cancel_.load() && worker_.finished());
    Screen screen = Screen::Busy;
    bool animating = false;
    bool pip_active = false;
    bool pip_live_active = false;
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
        pip_live_active = pip_visible_locked(screen_) && pip_live_ && !pip_paused_;
    }
    if (pip_live_active && video_frame_dirty_.load(std::memory_order_acquire)) {
        dirty = true;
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
    bool pip_video_dirty = false;
    if (pip_live_active) {
        pip_video_dirty = video_frame_dirty_.exchange(false, std::memory_order_acq_rel);
    } else {
        video_frame_dirty_.store(false, std::memory_order_release);
    }
    const bool draw_now = dirty || pip_video_dirty || animating || settled_edge || pending_ui_screenshot_ ||
                          rejected_.load() || (after_cancel_.load() && worker_.finished());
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

// OS foreground/background: pause media (or tear down active streams when required for driving
// safety, e.g. AAOS) and release input while hidden, then restore on return.
void App::set_app_background(bool background) {
    if (app_backgrounded_.load(std::memory_order_acquire) == background) return;
    if (!background) {
        // Handle a disconnect that happened while the process was suspended in background
        // BEFORE flipping app_backgrounded_ so transient drops defer cleanly and resume with 0ms delay.
        // Serialize against on_stream_created(nullptr) under m_ and require published UI ownership.
        bool dead_published_stream = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            const bool published =
                streaming_screen_.load(std::memory_order_acquire) || session_overlay_;
            dead_published_stream = published && stream_ != nullptr && !stream_->running();
        }
        if (dead_published_stream) {
            shell_events_.fetch_and(~shell_event::kSession, std::memory_order_acq_rel);
            service_stream_events();
        }
    }
    uint64_t bg_video_frames = 0;
    int64_t bg_video_flowing_ms = 0;
    if (background) {
        // Only read stats from a UI-published stream (never an unpublished worker-owned launch).
        Stream *published_stream = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_);
            const bool published =
                streaming_screen_.load(std::memory_order_acquire) || session_overlay_;
            if (published) published_stream = stream_;
        }
        if (published_stream != nullptr) {
            const StreamStats snap = published_stream->stats();
            bg_video_frames = snap.video_frames;
            bg_video_flowing_ms = static_cast<int64_t>(snap.video_flowing_ms);
        }
    }
    app_backgrounded_.store(background, std::memory_order_release);
    bool pause_session = false;
    bool stop_session = false;
    bool resume_session_state = false;
    bool pip_live = false;
    bool have_stream = false;
    if (background) {
        bool finished_boot = false;
        bool stop_chime = false;
        const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
        {
            std::lock_guard<std::mutex> lock(m_);
            reconnect_.on_backgrounded(clock_.monotonic_ms(), bg_video_frames, bg_video_flowing_ms);
            cancel_scroll_momentum_locked();
            if (boot_intro_.should_finish_on_background(cur_s)) {
                finished_boot = finish_boot_intro_locked();
            } else {
                boot_intro_.note_background(cur_s);
            }
            stop_chime = boot_intro_.should_stop_chime_on_background(finished_boot, boot_chime_started_);
            release_pad_locked();
            have_stream = stream_ != nullptr;
            const bool stream_running = stream_ != nullptr && stream_->running();
            const bool launching_stream = screen_ == Screen::Busy && !busy_meta_.empty();
            const auto bg_action = application::resolve_background_stream_action(
                platform_.capabilities(), have_stream, stream_running, pip_paused_, launching_stream);
            if (bg_action == application::BackgroundStreamAction::CancelLaunch) {
                // Worker exclusively owns session_use_case_ and stream_adapter_.stream_ during
                // Screen::Busy launch; signal cancellation only so the worker unwinds off-thread.
                cancel_auto_reconnect_locked(true);
                app_paused_stream_ = false;
                cancel_ = true;
                after_cancel_ = true;
                busy_title_ = "Cancelling\xE2\x80\xA6";
                busy_detail_.clear();
                if (stream_) stream_->cancel();
            } else if (bg_action == application::BackgroundStreamAction::Stop) {
                cancel_auto_reconnect_locked(true);
                stop_session = true;
                app_paused_stream_ = false;
                if (screen_ == Screen::Streaming) {
                    screen_ = Screen::Home;
                    streaming_screen_.store(false, std::memory_order_release);
                    normalize_shell_focus_locked();
                }
            } else if (bg_action == application::BackgroundStreamAction::Pause) {
                app_paused_stream_ = true;
                pause_session = true;
            }
            refresh_input_live_locked();
        }
        reset_guide_detectors();
        if (stop_chime) stop_boot_chime();
        const bool was_exclusive = cloudgame_on_;
        window_.set_gamepad_exclusive(false);
        cloudgame_on_ = false;
        if (was_exclusive && streaming_change_cb_) streaming_change_cb_(false);
        ui_.release_cached_layer();
        if (stop_session) {
            LOGI("main", "Platform requires stream teardown on background; stopping active session");
            stop_stream(true, false);
        } else if (pause_session) {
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
    bool launch_deferred_reconnect = false;
    Stream *fg_published_stream = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_);
        const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
        if (boot_intro_.consume_long_background(cur_s)) finished_boot = finish_boot_intro_locked();
        if (screen_ == Screen::Busy && !quit_.load(std::memory_order_acquire)) {
            launch_deferred_reconnect = reconnect_.on_foreground_resumed(
                platform_.capabilities().stop_stream_on_background, clock_.monotonic_ms());
        } else if (reconnect_.phase == application::ReconnectPhase::DeferredUntilForeground) {
            cancel_auto_reconnect_locked(true);
        }
        resume_session_state = app_paused_stream_;
        app_paused_stream_ = false;
        const bool published =
            streaming_screen_.load(std::memory_order_acquire) || session_overlay_;
        have_stream = stream_ != nullptr;
        pip_live = stream_ && session_overlay_ && pip_live_ && !pip_paused_;
        if (!launch_deferred_reconnect && published && stream_ && stream_->running()) {
            fg_published_stream = stream_;
        }
        refresh_input_live_locked();
    }
    if (fg_published_stream != nullptr) {
        const uint64_t fg_frames = fg_published_stream->stats().video_frames;
        std::lock_guard<std::mutex> lock(m_);
        reconnect_.on_foreground_stream_resumed(fg_frames);
    }
    if (finished_boot) stop_boot_chime();
    if (launch_deferred_reconnect) {
        drew_transparent_ = false;
        drew_stream_menu_ = false;
        mark_ui_dirty();
        mark_stream_dirty();
        set_companion_background(false);
        set_google_cast_background(false);
        LOGI("main", "App entered foreground; launching deferred seamless reconnect immediately");
        launch_auto_reconnect_attempt();
        return;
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
    bool already_cancelled = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_ = stream;
        stream_live_.store(stream, std::memory_order_release);
        already_cancelled = stream != nullptr && cancel_.load(std::memory_order_acquire);
        if (stream) defer_startup_refresh_locked();
    }
    if (already_cancelled) stream->cancel();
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


}  // namespace xs::tv::app_detail
