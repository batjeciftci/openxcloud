#include "tv_app.hpp"

namespace xs::tv::app_detail {

void App::refresh_settings_rows() {
    const ports::PlatformCapabilities caps = platform_.capabilities();
    const bool rx = caps.supports_companion_receiver && companion_ != nullptr;
    const bool tx = caps.supports_companion_sender && companion_ != nullptr;
    int paired_count = 0;
    if (rx) paired_count = static_cast<int>(companion_->paired_peers().size());
    else if (tx) paired_count = static_cast<int>(companion_->paired_tvs().size());
    settings_rows_ = settings_.rows(caps.modern_decoder, caps.in_app_bluetooth_pairing,
                                    auth_.selected_cloud_region(), auth_.cloud_regions(), current_version_,
                                    caps.supports_fluid_motion, rx, tx, paired_count,
                                    caps.supports_external_display_settings, google_cast_supported(),
                                    supports_1440p_, caps.supports_display_mode,
                                    caps.supports_video_upscaling);
    sync_settings_selection_locked();
}

void App::sync_display_mode_from_window_locked() {
    if (!platform_.capabilities().supports_display_mode) return;
    settings_.display_mode = window_.is_fullscreen() ? 1 : 0;
}

void App::sync_controller_settings() {
    layout_atomic_ = settings_.layout;
    rumble_atomic_.store(settings_.effective_rumble_level(), std::memory_order_release);
    const int trigger_sens =
        std::clamp(settings_.trigger_sensitivity, 0, Settings::kTriggerSensitivityCount - 1);
    trigger_sensitivity_atomic_.store(trigger_sens, std::memory_order_release);
    game_input_.set_layout(settings_.layout);
    shell_input_.set_layout(settings_.layout);
    const int deadzone = Settings::kDeadzonePct[std::clamp(settings_.deadzone, 0, 3)];
    game_input_.set_deadzone(deadzone);
    shell_input_.set_deadzone(deadzone);
    gamepads_.set_deadzone(deadzone);
    game_input_.set_trigger_sensitivity(trigger_sens);
    shell_input_.set_trigger_sensitivity(trigger_sens);
}

void App::apply_language() {
    const int idx = std::clamp(settings_.ui_locale, 0, Settings::kUiLocaleCount - 1);
    if (idx == 0) i18n::set_language(platform_.system_locale());
    else i18n::set_language(Settings::kUiLocaleCodes[idx]);
}

void App::cycle_setting(int dir) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const std::string &label = settings_rows_[settings_focus_].label;
    if (label == "Video quality")
        settings_.resolution = settings_.cycle_resolution(
            dir, platform_.capabilities().modern_decoder, supports_1440p_);
    else if (label == "Frame rate") settings_.fps_mode = (settings_.fps_mode + dir + 3) % 3;
    else if (label == "Maximum bitrate")
        settings_.bitrate =
            (settings_.bitrate + dir + Settings::kBitrateCount) % Settings::kBitrateCount;
    else if (label == "Adaptive bitrate")
        settings_.adaptive_bitrate =
            (settings_.adaptive_bitrate + dir + Settings::kAdaptiveBitrateCount) %
            Settings::kAdaptiveBitrateCount;
    else if (label == "Video codec") settings_.codec_profile = (settings_.codec_profile + dir + 3) % 3;
    else if (label == "Aspect ratio") {
        settings_.aspect_ratio =
            (settings_.aspect_ratio + dir + Settings::kAspectRatioCount) % Settings::kAspectRatioCount;
        sink_.set_aspect_ratio(settings_.aspect_ratio);
    } else if (label == "Display mode") {
        settings_.display_mode =
            (settings_.display_mode + dir + Settings::kDisplayModeCount) % Settings::kDisplayModeCount;
    } else if (label == "Video upscaling") {
        settings_.video_upscaling =
            (settings_.effective_video_upscaling() + dir + Settings::kVideoUpscalingCount) %
            Settings::kVideoUpscalingCount;
        sink_.set_video_upscaling(settings_.effective_video_upscaling(),
                                  settings_.effective_video_sharpness_pct());
        mark_stream_dirty();
    } else if (label == "Sharpness") {
        settings_.video_sharpness =
            (settings_.effective_video_sharpness_index() + dir + Settings::kVideoSharpnessCount) %
            Settings::kVideoSharpnessCount;
        sink_.set_video_upscaling(settings_.effective_video_upscaling(),
                                  settings_.effective_video_sharpness_pct());
        mark_stream_dirty();
    } else if (label == "Audio buffer") {
        settings_.audio = (settings_.audio + dir + Settings::kAudioCount) % Settings::kAudioCount;
        const int target_ms = settings_.effective_audio_target_ms();
        if (stream_) stream_->set_audio_target_ms(target_ms);
        else sink_.set_audio_target_ms(target_ms);
    } else if (label == "Stream language")
        settings_.locale = (settings_.locale + dir + Settings::kLocaleCount) % Settings::kLocaleCount;
    else if (label == "Language")
        settings_.ui_locale = (settings_.ui_locale + dir + Settings::kUiLocaleCount) % Settings::kUiLocaleCount;
    else if (label == "Performance overlay") {
        settings_.hud = (settings_.hud + dir + Settings::kHudModeCount) % Settings::kHudModeCount;
        mark_stream_dirty();
    } else if (label == "Cloud region") {
        std::vector<std::string> opts = {""};
        auto regions = auth_.cloud_regions();
        opts.insert(opts.end(), regions.begin(), regions.end());
        if (opts.size() <= 1) return;
        int cur = 0;
        for (size_t i = 0; i < opts.size(); i++)
            if (opts[i] == settings_.region) cur = static_cast<int>(i);
        cur = (cur + dir + static_cast<int>(opts.size())) % static_cast<int>(opts.size());
        settings_.region = opts[static_cast<size_t>(cur)];
        auth_.set_preferred_region(settings_.region);
        region_refresh_pending_ = true;
        request_refresh();  // let Home's background refresh re-fetch tokens/catalog for the region
        LOGI("main", "Cloud region preference: %s", settings_.region.empty() ? "Auto" : settings_.region.c_str());
    } else if (label == "Bypass region lock") {
        int cur = 0;
        for (int i = 0; i < Settings::kRegionBypassCount; i++)
            if (settings_.region_bypass == Settings::kRegionBypassCodes[i]) cur = i;
        cur = (cur + dir + Settings::kRegionBypassCount) % Settings::kRegionBypassCount;
        settings_.region_bypass = Settings::kRegionBypassCodes[cur];
        auth_.set_region_bypass(settings_.region_bypass);
        region_refresh_pending_ = true;
        request_refresh();  // let Home's background refresh re-login with the selected bypass IP
        LOGI("main", "Region lock bypass: %s", settings_.region_bypass.c_str());
    } else if (label == "Prefer IPv6") settings_.prefer_ipv6 = (settings_.prefer_ipv6 + dir + 2) % 2;
    else if (label == "UI animations") {
        settings_.ui_animations =
            (settings_.ui_animations + dir + Settings::kUiAnimationCount) % Settings::kUiAnimationCount;
        sync_motion_tier_locked();
    } else if (label == "Startup sound") settings_.startup_sound = (settings_.startup_sound + dir + 2) % 2;
    else if (label == "Allow phone controllers")
        settings_.companion_receiver =
            settings_.effective_companion_receiver(companion_receiver_enabled()) ? 0 : 1;
    else if (label == "High contrast") {
        settings_.high_contrast = (settings_.high_contrast + dir + 2) % 2;
        sync_accessibility_locked();
    } else if (label == "Text size") {
        settings_.text_scale =
            (settings_.text_scale + dir + Settings::kTextScaleCount) % Settings::kTextScaleCount;
        sync_accessibility_locked();
    } else if (label == "UI scale") {
        settings_.ui_scale =
            (settings_.ui_scale + dir + Settings::kUiScaleCount) % Settings::kUiScaleCount;
    } else if (label == "Local co-op") settings_.local_coop = (settings_.local_coop + dir + 2) % 2;
    else if (label == "Google Cast (Experimental)") {
        settings_.experimental_google_cast = !settings_.experimental_google_cast;
        if (!settings_.experimental_google_cast) {
            on_experimental_google_cast_disabled_locked();
        }
    }
}

void App::cycle_controller_setting(int dir) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const std::string &label = settings_rows_[settings_focus_].label;
    if (label == "Controller layout") settings_.layout = (settings_.layout + dir + 4) % 4;
    else if (label == "Controller deadzone") settings_.deadzone = (settings_.deadzone + dir + 4) % 4;
    else if (label == "Controller rumble")
        settings_.set_rumble_level(
            (settings_.effective_rumble_level() + dir + Settings::kRumbleCount) % Settings::kRumbleCount);
    else if (label == "Trigger sensitivity")
        settings_.trigger_sensitivity =
            (settings_.trigger_sensitivity + dir + Settings::kTriggerSensitivityCount) %
            Settings::kTriggerSensitivityCount;
    sync_controller_settings();
}

void App::return_to_settings() {
    std::lock_guard<std::mutex> lock(m_);
    if (pair_return_screen_ == Screen::Settings) {
        screen_ = Screen::Settings;
        settings_confirm_action_ = 0;
        settings_dialog_focus_ = 1;
        settings_editing_ = false;
        close_update_dialog_locked();
        close_rollback_dialog_locked();
        close_diagnostics_dialog_locked();
        shell_.header_focused = false;
        return;
    }
    if (pair_return_screen_ == Screen::GameDetail) {
        screen_ = Screen::GameDetail;
        shell_.header_focused = false;
        return;
    }
    screen_ = (pair_return_screen_ == Screen::Library || pair_return_screen_ == Screen::Consoles)
                  ? pair_return_screen_
                  : Screen::Home;
    shell_.header_focused = false;
    shell_.header_cursor = screen_ == Screen::Library   ? screens::shell_focus::kLibrary
                             : screen_ == Screen::Consoles ? screens::shell_focus::kConsoles
                                                           : screens::shell_focus::kHome;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    normalize_shell_focus_locked();
}

void App::open_controllers() {
    if (platform_.capabilities().in_app_bluetooth_pairing) {
        {
            std::lock_guard<std::mutex> lock(m_);
            pair_return_screen_ = (screen_ == Screen::Settings || screen_ == Screen::Library ||
                                   screen_ == Screen::Consoles || screen_ == Screen::GameDetail)
                                      ? screen_
                                      : Screen::Home;
            pair_state_ = {};
            pair_state_.can_pair = true;
            pair_state_.focus = 0;
            pair_state_.status = "Loading paired controllers\xE2\x80\xA6";
            screen_ = Screen::Pair;
            shell_.header_focused = false;
        }
        set_failure_title("Couldn\xE2\x80\x99t read paired controllers");
        run([this] { job_refresh_bt(); }, "", false);
        on_error_ok_ = [this] { open_controllers(); };
        on_error_back_ = [this] { return_to_settings(); };
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        pair_return_screen_ = (screen_ == Screen::Settings || screen_ == Screen::Library ||
                               screen_ == Screen::Consoles || screen_ == Screen::GameDetail)
                                  ? screen_
                                  : Screen::Home;
        pair_state_ = {};
        pair_state_.can_pair = false;
        pair_state_.status = "Loading paired controllers\xE2\x80\xA6";
        screen_ = Screen::Pair;
        shell_.header_focused = false;
    }
    set_failure_title("Couldn\xE2\x80\x99t read paired controllers");
    run([this] { job_refresh_bt(); }, "", false);
    on_error_ok_ = [this] { open_controllers(); };
    on_error_back_ = [this] { return_to_settings(); };
}

void App::open_settings() {
    std::unique_lock<std::mutex> lock(m_);
    open_settings_locked();
}

void App::restore_defaults() {
    const bool coop_before = settings_.local_coop != 0;
    settings_.defaults();
    library_.sort = LibrarySort::Default;
    library_.selected_genre.clear();
    apply_filter_locked();
    auth_.set_preferred_region("");
    region_refresh_pending_ = true;
    auth_.set_region_bypass("off");
    request_refresh();
    settings_.save(storage_);
    sink_.set_aspect_ratio(settings_.aspect_ratio);
    sink_.set_video_upscaling(settings_.effective_video_upscaling(),
                              settings_.effective_video_sharpness_pct());
    const int default_audio_ms = settings_.effective_audio_target_ms();
    if (stream_) stream_->set_audio_target_ms(default_audio_ms);
    else sink_.set_audio_target_ms(default_audio_ms);
    sync_controller_settings();
    sync_motion_tier_locked();
    sync_accessibility_locked();
    (void)sync_ui_scale_viewport_locked();
    clamp_portable_scroll_offsets_locked();
    apply_language();
    ui_.clear_text_caches();
    drew_transparent_ = false;
    drew_stream_menu_ = false;
    drawn_pad_lost_ = false;
    drew_idle_ = 0;
    mark_ui_dirty();
    mark_stream_dirty();
    settings_category_ = screens::kGroupAudioVideo;
    settings_focus_ = 0;
    settings_category_focus_ = false;
    settings_editing_ = false;
    settings_scroll_px_ = 0;
    settings_touch_scroll_active_ = false;
    if (tv_pair_modal_.open) close_tv_companion_pair_modal_locked();
    if (tv_approval_modal_.open) (void)close_tv_approval_modal_locked();
    if (cast_modal_.open) close_cast_modal_locked();
    if (google_cast_modal_.open) close_google_cast_modal_locked();
    last_discovered_tvs_.clear();
    last_google_cast_devices_.clear();
    if (google_cast_controller_active_.load(std::memory_order_acquire) ||
        (google_cast_ && google_cast_->active())) {
        google_cast_stop_pending_.store(true, std::memory_order_release);
        request_shell_event(shell_event::kGoogleCast);
    }
    refresh_settings_rows();
    sync_settings_selection_locked();
    toasts_.push("settings_reset", i18n::tr("Settings reset to defaults"), clock_.monotonic_ms(), 5000);
    if (coop_before != (settings_.local_coop != 0) && stream_) {
        LOGI("input", "Local co-op preference reset to off during active session; restart required to apply input mode");
        toasts_.push("coop_restart", i18n::tr("Local co-op changed. Restart the session to apply the new input mode."),
                     clock_.monotonic_ms(), 10000);
    }
    LOGI("main", "Settings restored to defaults");
}

void App::apply_cycle_settings_locked(int dir, std::unique_lock<std::mutex> &lock) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const bool coop_before = settings_.local_coop != 0;
    const bool rx_before = companion_receiver_active_setting();
    const int ui_locale_before = settings_.ui_locale;
    const int ui_scale_before = settings_.ui_scale;
    const int display_mode_before = settings_.display_mode;
    cycle_setting(dir);
    cycle_controller_setting(dir);
    const bool coop_changed = coop_before != (settings_.local_coop != 0);
    const bool rx_changed = rx_before != companion_receiver_active_setting();
    const bool ui_scale_changed = settings_.ui_scale != ui_scale_before;
    const bool display_mode_changed =
        platform_.capabilities().supports_display_mode && settings_.display_mode != display_mode_before;
    if (display_mode_changed) {
        const bool want_fullscreen = settings_.display_mode == 1;
        lock.unlock();
        const bool applied = window_.set_fullscreen(want_fullscreen);
        if (applied) on_viewport_changed();
        lock.lock();
        sync_display_mode_from_window_locked();
    }
    if (settings_.ui_locale != ui_locale_before) {
        apply_language();
        ui_.clear_text_caches();
        mark_ui_dirty();
    }
    if (ui_scale_changed) {
        (void)sync_ui_scale_viewport_locked();
        art_hash_valid_ = false;
        art_req_dirty_.store(true, std::memory_order_release);
        clamp_portable_scroll_offsets_locked();
        const auto resync_mode = ui::resolve_viewport_video_resync(
            ui_.form_factor(), stream_ != nullptr, session_overlay_, pip_live_, pip_paused_, true);
        drew_transparent_ = false;
        drew_stream_menu_ = false;
        drawn_pad_lost_ = false;
        drew_idle_ = 0;
        mark_ui_dirty();
        mark_stream_dirty();
        if (resync_mode != ui::ViewportVideoResyncMode::None) {
            lock.unlock();
            if (resync_mode == ui::ViewportVideoResyncMode::PipRect) {
                const screens::PipRect r = screens::pip_rect(ui_);
                set_ndl_display_rect(r);
            } else if (resync_mode == ui::ViewportVideoResyncMode::Fullscreen) {
                set_ndl_fullscreen();
            }
            lock.lock();
        }
    }
    apply_language();
    settings_.save(storage_);
    if (rx_changed) {
        lock.unlock();
        sync_companion_receiver_state();
        lock.lock();
    }
    refresh_settings_rows();
    sync_settings_selection_locked();
    if (ui::supports_touch_drag_scroll(ui_.layout_mode())) {
        const auto sm =
            screens::settings_scroll_metrics(ui_, settings_rows_, settings_category_, settings_focus_);
        settings_scroll_px_ = ui::clamp_scroll_px(settings_scroll_px_, sm.max_scroll_px, ui_.layout_mode());
        if (sm.max_scroll_px <= 0) settings_touch_scroll_active_ = false;
    }
    if (coop_changed && stream_) {
        LOGI("input", "Local co-op preference changed to %s during active session; restart required to apply input mode",
             settings_.local_coop ? "on" : "off");
        toasts_.push("coop_restart", i18n::tr("Local co-op changed. Restart the session to apply the new input mode."),
                     clock_.monotonic_ms(), 10000);
    }
}

void App::record_diagnostic_error_locked(const std::string &stage, const std::string &raw_error) {
    last_diag_stage_ = application::sanitize_diagnostic_text(stage, 24);
    if (last_diag_stage_.empty()) last_diag_stage_ = "error";
    last_diag_error_ = application::sanitize_diagnostic_text(raw_error, 240);
}

std::string App::build_diagnostic_card_locked() const {
    application::DiagnosticCardInput in;
    in.app_version = current_version_.empty() ? std::string("dev") : current_version_;
    in.channel = kPreviewBuild ? "preview" : "release";
    in.platform_label = platform_release_;
#if defined(__EMSCRIPTEN__)
    in.abi = "wasm32";
#elif defined(__aarch64__)
    in.abi = "arm64-v8a";
#elif defined(__arm__)
    in.abi = "armeabi-v7a";
#elif defined(__x86_64__)
    in.abi = "x86_64";
#elif defined(__i386__)
    in.abi = "x86";
#else
    in.abi = "unknown";
#endif
    in.device_model = platform_.device_model();
    SDL_RendererInfo rinfo{};
    if (ui_.renderer() && SDL_GetRendererInfo(ui_.renderer(), &rinfo) == 0 && rinfo.name) {
        in.renderer = rinfo.name;
    }
    const char *audio_drv = SDL_GetCurrentAudioDriver();
    in.audio_info = (audio_drv && audio_drv[0]) ? std::string(audio_drv) : std::string("n/a");
    in.decoder = platform_.capabilities().modern_decoder ? "H.264 modern" : "H.264 legacy";
    in.region_bypass = settings_.region_bypass.empty() ? "off" : settings_.region_bypass;
    in.region = settings_.region.empty() ? auth_.selected_cloud_region() : settings_.region;
    if (in.region.empty()) in.region = "auto";
    in.audio_buffer_ms = Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)];
    in.stage = last_diag_stage_.empty() ? "idle" : last_diag_stage_;
    in.error_summary = last_diag_error_;
    return application::format_diagnostic_card(in);
}

void App::open_diagnostics_dialog_locked() {
    diagnostics_card_text_ = build_diagnostic_card_locked();
    diagnostics_dialog_ = true;
    mark_ui_dirty();
}

void App::close_diagnostics_dialog_locked() {
    if (!diagnostics_dialog_) return;
    diagnostics_dialog_ = false;
    diagnostics_card_text_.clear();
    mark_ui_dirty();
}

void App::open_rollback_dialog_locked() {
    rollback_dialog_ = true;
    rollback_version_ = current_version_.empty() ? std::string("dev") : current_version_;
    rollback_browser_error_ = false;
    // Default to Close on two-button modal so accidental presses never open the browser.
    rollback_dialog_focus_ = platform_.capabilities().supports_browser_open ? 1 : 0;
    mark_ui_dirty();
}

void App::close_rollback_dialog_locked() {
    if (!rollback_dialog_) return;
    rollback_dialog_ = false;
    rollback_dialog_focus_ = 1;
    rollback_browser_error_ = false;
    mark_ui_dirty();
}

void App::activate_rollback_dialog_locked(std::unique_lock<std::mutex> &lock) {
    (void)lock;
    if (!platform_.capabilities().supports_browser_open || rollback_dialog_focus_ == 1) {
        close_rollback_dialog_locked();
        return;
    }
    if (browser_running_.load(std::memory_order_acquire)) return;
    const std::string url = application::kReleasesListUrl;
    if (!application::is_releases_list_url(url)) {
        rollback_browser_error_ = true;
        return;
    }
    if (browser_thread_.joinable()) browser_thread_.join();
    browser_launch_kind_.store(1, std::memory_order_release);
    browser_running_.store(true, std::memory_order_release);
    browser_result_pending_.store(false, std::memory_order_release);
    browser_thread_done_.store(false, std::memory_order_release);
    browser_thread_ = std::thread([this, url] {
        ThreadDoneGuard done{browser_thread_done_};
        browser_result_ = platform_.open_url(url);
        browser_result_pending_.store(true, std::memory_order_release);
        wake_ui();
    });
}

void App::activate_settings_action_locked(std::unique_lock<std::mutex> &lock) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const std::string label = settings_rows_[static_cast<size_t>(settings_focus_)].label;
    if (label == "Controllers") {
        lock.unlock();
        open_controllers();
        return;
    }
    if (label == "Pair phone controller") {
        lock.unlock();
        open_tv_companion_pair_modal();
        return;
    }
    if (label == "Phone controller for TV") {
        lock.unlock();
        open_cast_modal(true);
        return;
    }
    if (label == "External display / Cast screen") {
        lock.unlock();
        if (!platform_.open_system_cast_settings()) {
            std::lock_guard<std::mutex> relock(m_);
            toasts_.push("ext_display_settings", i18n::tr("Couldn't open display settings"),
                         clock_.monotonic_ms(), 4000);
            mark_ui_dirty();
        }
        return;
    }
    if (label == "Check for updates") {
        lock.unlock();
        start_manual_update_check();
        return;
    }
    if (label == "Previous versions") {
        open_rollback_dialog_locked();
        return;
    }
    if (label == "Diagnostics") {
        open_diagnostics_dialog_locked();
        return;
    }
    if (label == "Sign out") {
        if (application::session_is_active(session_activity_locked())) {
            toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                         clock_.monotonic_ms(), 5000);
            mark_ui_dirty();
            return;
        }
        settings_confirm_action_ = 1;
        settings_dialog_focus_ = 1;
        return;
    }
    settings_confirm_action_ = 2;
    settings_dialog_focus_ = 1;
}

void App::settings_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    settings_key_locked(k, lock);
}

void App::settings_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (diagnostics_dialog_) {
        if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Confirm) {
            close_diagnostics_dialog_locked();
        }
        return;
    }
    if (rollback_dialog_) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            close_rollback_dialog_locked();
        } else if (k == UiAction::Confirm) {
            activate_rollback_dialog_locked(lock);
        } else if (platform_.capabilities().supports_browser_open) {
            rollback_dialog_focus_ =
                application::step_two_button_dialog_focus(rollback_dialog_focus_, k, true);
        }
        return;
    }
    if (update_dialog_ != screens::update_dialog::kNone) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            close_update_dialog_locked();
        } else if (k == UiAction::Confirm) {
            activate_update_dialog_locked(lock);
        } else if (screens::update_dialog::two_buttons(update_dialog_)) {
            update_dialog_focus_ = application::step_two_button_dialog_focus(update_dialog_focus_, k, true);
        }
        return;
    }
    if (settings_confirm_action_ != 0) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            settings_confirm_action_ = 0;
            settings_dialog_focus_ = 1;
        } else if (k == UiAction::Confirm) {
            const int action = settings_confirm_action_;
            const bool do_it = settings_dialog_focus_ == 0;
            settings_confirm_action_ = 0;
            settings_dialog_focus_ = 1;
            if (do_it) {
                if (action == 1) {
                    lock.unlock();
                    sign_out();
                } else if (action == 2) {
                    const int ui_scale_before = settings_.ui_scale;
                    const int display_mode_before = settings_.display_mode;
                    restore_defaults();
                    const bool display_mode_changed =
                        platform_.capabilities().supports_display_mode &&
                        settings_.display_mode != display_mode_before;
                    const bool want_fullscreen = settings_.display_mode == 1;
                    const auto resync_mode = ui::resolve_viewport_video_resync(
                        ui_.form_factor(), stream_ != nullptr, session_overlay_, pip_live_, pip_paused_,
                        settings_.ui_scale != ui_scale_before);
                    lock.unlock();
                    if (display_mode_changed) {
                        if (window_.set_fullscreen(want_fullscreen)) on_viewport_changed();
                    }
                    if (resync_mode == ui::ViewportVideoResyncMode::PipRect) {
                        const screens::PipRect r = screens::pip_rect(ui_);
                        set_ndl_display_rect(r);
                    } else if (resync_mode == ui::ViewportVideoResyncMode::Fullscreen) {
                        set_ndl_fullscreen();
                    }
                    wipe_companion_state(false);
                    sync_companion_receiver_state();
                    lock.lock();
                    sync_display_mode_from_window_locked();
                    refresh_settings_rows();
                }
            }
        } else {
            settings_dialog_focus_ =
                application::step_two_button_dialog_focus(settings_dialog_focus_, k, true);
        }
        return;
    }

    if (!settings_rows_.empty()) sync_settings_selection_locked();
    std::vector<application::SettingsRowMeta> meta;
    meta.reserve(settings_rows_.size());
    for (const auto &row : settings_rows_) meta.push_back({row.group, row.action, row.toggle});

    const int prev_category = settings_category_;
    const int prev_focus = settings_focus_;
    const bool prev_cat_focus = settings_category_focus_;
    application::SettingsNavState nav{settings_category_, settings_focus_, settings_category_focus_,
                                      settings_editing_};
    const auto outcome =
        application::step_settings_navigation(nav, meta, screens::kSettingCategories, k);
    settings_category_ = nav.category;
    settings_focus_ = nav.focus;
    settings_category_focus_ = nav.category_focus;
    settings_editing_ = nav.editing;
    if (settings_category_ != prev_category) {
        settings_scroll_px_ = 0;
        settings_touch_scroll_active_ = false;
    } else if (ui::supports_touch_drag_scroll(ui_.layout_mode()) && !settings_category_focus_ &&
               (settings_focus_ != prev_focus || prev_cat_focus)) {
        const auto sm =
            screens::settings_scroll_metrics(ui_, settings_rows_, settings_category_, settings_focus_);
        if (sm.max_scroll_px > 0 && sm.has_focus_row) {
            const int base_px = settings_touch_scroll_active_ ? settings_scroll_px_
                                                              : sm.focus_centered_scroll_px;
            settings_scroll_px_ = ui::sync_scroll_px_for_item(
                base_px, sm.focus_row_y, sm.focus_row_h, sm.avail_h, sm.max_scroll_px, 12,
                ui_.layout_mode());
            settings_touch_scroll_active_ = true;
        } else {
            settings_scroll_px_ = 0;
            settings_touch_scroll_active_ = false;
        }
    }

    switch (outcome) {
        case application::SettingsNavOutcome::CloseSettings:
            settings_.save(storage_);
            LOGI("main", "Settings saved: max %u kbit/s, abr %s, audio %d ms, %s, fps %s, locale %s, hud %d, codec %s, aspect %s, ipv6 %d, coop %d, region %s",
                 Settings::kBitrates[std::clamp(settings_.bitrate, 0, Settings::kBitrateCount - 1)],
                 Settings::kAdaptiveBitrateCodes[std::clamp(settings_.adaptive_bitrate, 0, Settings::kAdaptiveBitrateCount - 1)],
                 Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)],
                 settings_.resolution_label(platform_.capabilities().modern_decoder, supports_1440p_).c_str(),
                 settings_.fps_label(platform_.capabilities().modern_decoder).c_str(),
                 Settings::kLocales[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)], settings_.hud,
                 Settings::kCodecCodes[std::clamp(settings_.codec_profile, 0, 2)],
                 Settings::kAspectRatioCodes[std::clamp(settings_.aspect_ratio, 0, Settings::kAspectRatioCount - 1)],
                 settings_.prefer_ipv6,
                 settings_.local_coop, settings_.region.empty() ? "auto" : settings_.region.c_str());
            if (session_overlay_ && stream_ && (k == UiAction::Back || k == UiAction::Exit)) {
                lock.unlock();
                resume_session();
                return;
            }
            close_settings_locked();
            return;
        case application::SettingsNavOutcome::CyclePrev:
            apply_cycle_settings_locked(-1, lock);
            return;
        case application::SettingsNavOutcome::CycleNext:
        case application::SettingsNavOutcome::ToggleImmediate:
            apply_cycle_settings_locked(1, lock);
            return;
        case application::SettingsNavOutcome::TriggerAction:
            activate_settings_action_locked(lock);
            return;
        case application::SettingsNavOutcome::None:
            return;
    }
}

}  // namespace xs::tv::app_detail
