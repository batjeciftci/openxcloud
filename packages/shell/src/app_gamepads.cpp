#include "tv_app.hpp"
#include "app_clock_internal.hpp"
#include "application/frame_policy.hpp"

namespace xs::tv::app_detail {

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
                                      : apply_trigger_sensitivity(
                                            apply_controller_layout(
                                                raw, layout_atomic_.load(std::memory_order_acquire)),
                                            trigger_sensitivity_atomic_.load(std::memory_order_acquire)))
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
        const uint16_t prev_btns = last_pad_buttons_[static_cast<size_t>(index)].exchange(
            phys_present ? raw.buttons : 0, std::memory_order_acq_rel);
        const uint16_t newly_pressed = phys_present ? static_cast<uint16_t>(raw.buttons & ~prev_btns) : 0;
        if (phys_present && (update.presence_changed || any_input) &&
            preflight_open_.load(std::memory_order_acquire)) {
            preflight_auto_resume_.store(true, std::memory_order_release);
            wake_ui();
        }
        if (newly_pressed != 0) {
            last_pad_pressed_slot_.store(index, std::memory_order_release);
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
    if (!keys.empty()) {
        clear_pointer_hover();
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_scroll_momentum_locked();
        }
        set_touch_input_mode(false);
    }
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
        cancel_auto_reconnect_locked();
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
    if (cloudgame_on_) {
        window_.set_gamepad_exclusive(false);
        cloudgame_on_ = false;
        if (streaming_change_cb_) streaming_change_cb_(false);
    }
    if (diagnostics_) diagnostics_->set_wake_callback({});
}

bool App::handle_sdl_event(const SDL_Event &e) {
    if (event_filter_hook_ && event_filter_hook_(e)) return true;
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
            // Discrete mouse wheel notches scroll directly without arming touch flick inertia.
            scroll_pointer_logical(static_cast<float>(wy) * 96.0f, false);
        }
        return true;
    }
    if (e.type == SDL_FINGERDOWN) {
        std::lock_guard<std::mutex> lock(m_);
        cancel_scroll_momentum_locked();
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
        bool in_boot = false;
        bool skipped_boot = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_scroll_momentum_locked();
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
        set_touch_input_mode(true);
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
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_scroll_momentum_locked();
    }
    const int sc = static_cast<int>(e.key.keysym.scancode);
    const int sym = static_cast<int>(e.key.keysym.sym);
    if (ui::key_exits_touch_mode(sc, sym, static_cast<int>(SDL_SCANCODE_AC_BACK),
                                 static_cast<int>(SDLK_AC_BACK))) {
        set_touch_input_mode(false);
    }
    if (last_input_pad_.exchange(false)) mark_ui_dirty();
    last_input_ps_ = false;
    if (cast_modal_open_atomic_.load(std::memory_order_acquire) && handle_cast_modal_text_key(e.key)) {
        return true;
    }
    if (sc == SDL_SCANCODE_AUDIOPLAY || sym == SDLK_AUDIOPLAY || sym == 415 || sym == 10252) {
        quick_launch_focused();
        return true;
    }
    on_key(platform_.map_key(sc, sym));
    return true;
}


}  // namespace xs::tv::app_detail
