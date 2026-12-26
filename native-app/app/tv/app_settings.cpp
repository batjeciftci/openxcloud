#include "app/tv/tv_app.hpp"

namespace xs::tv::app_detail {

void App::refresh_settings_rows() {
    const ports::PlatformCapabilities caps = platform_.capabilities();
    settings_rows_ = settings_.rows(caps.modern_decoder, caps.in_app_bluetooth_pairing,
                                    auth_.selected_cloud_region(), auth_.cloud_regions(), current_version_,
                                    caps.supports_fluid_motion);
    sync_settings_selection_locked();
}

void App::sync_controller_settings() {
    layout_atomic_ = settings_.layout;
    rumble_atomic_.store(settings_.rumble, std::memory_order_release);
    game_input_.set_layout(settings_.layout);
    shell_input_.set_layout(settings_.layout);
    const int deadzone = Settings::kDeadzonePct[std::clamp(settings_.deadzone, 0, 3)];
    game_input_.set_deadzone(deadzone);
    shell_input_.set_deadzone(deadzone);
    gamepads_.set_deadzone(deadzone);
}

void App::apply_language() {
    if (settings_.locale == 0) i18n::set_language(platform_.system_locale());
    else i18n::set_language(
        Settings::kLocaleCodes[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)]);
}

void App::cycle_setting(int dir) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const std::string &label = settings_rows_[settings_focus_].label;
    if (label == "Video quality")
        settings_.resolution = settings_.cycle_resolution(dir, platform_.capabilities().modern_decoder);
    else if (label == "Frame rate") settings_.fps_mode = (settings_.fps_mode + dir + 3) % 3;
    else if (label == "Maximum bitrate")
        settings_.bitrate =
            (settings_.bitrate + dir + Settings::kBitrateCount) % Settings::kBitrateCount;
    else if (label == "Video codec") settings_.codec_profile = (settings_.codec_profile + dir + 3) % 3;
    else if (label == "Audio buffer") settings_.audio = (settings_.audio + dir + 5) % 5;
    else if (label == "Stream language")
        settings_.locale = (settings_.locale + dir + Settings::kLocaleCount) % Settings::kLocaleCount;
    else if (label == "Cloud region") {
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
        request_refresh();  // let Home's background refresh re-fetch tokens/catalog for the region
        LOGI("main", "Cloud region preference: %s", settings_.region.empty() ? "Auto" : settings_.region.c_str());
    } else if (label == "Prefer IPv6") settings_.prefer_ipv6 = (settings_.prefer_ipv6 + dir + 2) % 2;
    else if (label == "Performance HUD") settings_.hud = (settings_.hud + dir + 2) % 2;
    else if (label == "UI animations") {
        settings_.ui_animations =
            (settings_.ui_animations + dir + Settings::kUiAnimationCount) % Settings::kUiAnimationCount;
        sync_motion_tier_locked();
    } else if (label == "Startup sound") settings_.startup_sound = (settings_.startup_sound + dir + 2) % 2;
    else if (label == "High contrast") {
        settings_.high_contrast = (settings_.high_contrast + dir + 2) % 2;
        sync_accessibility_locked();
    } else if (label == "Text size") {
        settings_.text_scale =
            (settings_.text_scale + dir + Settings::kTextScaleCount) % Settings::kTextScaleCount;
        sync_accessibility_locked();
    } else if (label == "Local co-op") settings_.local_coop = (settings_.local_coop + dir + 2) % 2;
}

void App::cycle_controller_setting(int dir) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const std::string &label = settings_rows_[settings_focus_].label;
    if (label == "Controller layout") settings_.layout = (settings_.layout + dir + 4) % 4;
    else if (label == "Controller deadzone") settings_.deadzone = (settings_.deadzone + dir + 4) % 4;
    else if (label == "Controller rumble") settings_.rumble = (settings_.rumble + dir + 2) % 2;
    sync_controller_settings();
}

void App::return_to_settings() {
    std::lock_guard<std::mutex> lock(m_);
    if (pair_return_screen_ == Screen::Settings) {
        screen_ = Screen::Settings;
        settings_confirm_action_ = 0;
        settings_dialog_focus_ = 1;
        close_update_dialog_locked();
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
    auth_.set_preferred_region("");
    request_refresh();
    settings_.save(storage_);
    sync_controller_settings();
    sync_motion_tier_locked();
    sync_accessibility_locked();
    apply_language();
    settings_category_ = screens::kGroupAudioVideo;
    settings_focus_ = 0;
    settings_category_focus_ = false;
    refresh_settings_rows();
    sync_settings_selection_locked();
    if (coop_before != (settings_.local_coop != 0) && stream_) {
        LOGI("input", "Local co-op preference reset to off during active session; restart required to apply input mode");
        toasts_.push("coop_restart", i18n::tr("Local co-op changed. Restart the session to apply the new input mode."),
                     clock_.monotonic_ms(), 10000);
    }
    LOGI("main", "Settings restored to defaults");
}

void App::apply_cycle_settings_locked(int dir) {
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
    const bool coop_before = settings_.local_coop != 0;
    cycle_setting(dir);
    cycle_controller_setting(dir);
    const bool coop_changed = coop_before != (settings_.local_coop != 0);
    apply_language();
    settings_.save(storage_);
    refresh_settings_rows();
    sync_settings_selection_locked();
    if (coop_changed && stream_) {
        LOGI("input", "Local co-op preference changed to %s during active session; restart required to apply input mode",
             settings_.local_coop ? "on" : "off");
        toasts_.push("coop_restart", i18n::tr("Local co-op changed. Restart the session to apply the new input mode."),
                     clock_.monotonic_ms(), 10000);
    }
}

void App::settings_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    settings_key_locked(k, lock);
}

void App::settings_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (update_dialog_ != screens::update_dialog::kNone) {
        if (k == UiAction::Left || k == UiAction::Right) {
            if (screens::update_dialog::two_buttons(update_dialog_)) update_dialog_focus_ ^= 1;
        } else if (k == UiAction::Back || k == UiAction::Exit) {
            close_update_dialog_locked();
        } else if (k == UiAction::Confirm) {
            activate_update_dialog_locked(lock);
        }
        return;
    }
    if (settings_confirm_action_ != 0) {
        if (k == UiAction::Left || k == UiAction::Right) {
            settings_dialog_focus_ ^= 1;
        } else if (k == UiAction::Back || k == UiAction::Exit) {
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
                    restore_defaults();
                }
            }
        }
        return;
    }
    if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu) {
        settings_.save(storage_);
        LOGI("main", "Settings saved: max %u kbit/s, audio %d ms, %s, fps %s, locale %s, hud %d, codec %s, ipv6 %d, coop %d, region %s",
             Settings::kBitrates[std::clamp(settings_.bitrate, 0, Settings::kBitrateCount - 1)],
             Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)],
             Settings::kResolutions[std::clamp(settings_.resolution, 0, Settings::kResolutionCount - 1)],
             settings_.fps_label(platform_.capabilities().modern_decoder).c_str(),
             Settings::kLocales[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)], settings_.hud,
             Settings::kCodecCodes[std::clamp(settings_.codec_profile, 0, 2)], settings_.prefer_ipv6,
             settings_.local_coop, settings_.region.empty() ? "auto" : settings_.region.c_str());
        if (session_overlay_ && stream_ && (k == UiAction::Back || k == UiAction::Exit)) {
            lock.unlock();
            resume_session();
            return;
        }
        close_settings_locked();
        return;
    }
    if (settings_rows_.empty()) return;
    sync_settings_selection_locked();
    const auto &rows = settings_rows_;

    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        settings_category_ = next_setting_group_locked(settings_category_, k == UiAction::PageDown ? 1 : -1);
        settings_category_focus_ = false;
        const int first = first_row_in_group_locked(settings_category_);
        if (first >= 0) settings_focus_ = first;
        return;
    }
    if (settings_category_focus_) {
        if (k == UiAction::Up || k == UiAction::Down) {
            settings_category_ = next_setting_group_locked(settings_category_, k == UiAction::Down ? 1 : -1);
            const int first = first_row_in_group_locked(settings_category_);
            if (first >= 0) settings_focus_ = first;
        } else if (k == UiAction::Confirm || k == UiAction::Right) {
            settings_category_focus_ = false;
            const int first = first_row_in_group_locked(settings_category_);
            if (first >= 0) settings_focus_ = first;
        }
        return;
    }
    const int first = first_row_in_group_locked(settings_category_);
    int last_in_group = first;
    for (int i = 0; i < static_cast<int>(rows.size()); i++)
        if (rows[static_cast<size_t>(i)].group == settings_category_) last_in_group = i;
    settings_focus_ = std::clamp(settings_focus_, std::max(0, first), std::max(0, last_in_group));
    const bool is_action = rows[static_cast<size_t>(settings_focus_)].action;
    if (k == UiAction::Up) {
        if (settings_focus_ <= first) {
            settings_category_focus_ = true;
        } else {
            settings_focus_--;
            while (settings_focus_ > first && rows[static_cast<size_t>(settings_focus_)].group != settings_category_)
                settings_focus_--;
        }
        return;
    }
    if (k == UiAction::Down) {
        if (settings_focus_ < last_in_group) {
            settings_focus_++;
            while (settings_focus_ < last_in_group &&
                   rows[static_cast<size_t>(settings_focus_)].group != settings_category_)
                settings_focus_++;
        }
        return;
    }
    if (k == UiAction::Left || k == UiAction::Right) {
        if (is_action) {
            if (k == UiAction::Left) {
                settings_category_focus_ = true;
            } else {
                // Right on an action row activates it (same as Confirm).
                k = UiAction::Confirm;
            }
        } else {
            apply_cycle_settings_locked(k == UiAction::Right ? 1 : -1);
            return;
        }
    }
    if (k == UiAction::Confirm) {
        if (is_action) {
            const std::string label = rows[static_cast<size_t>(settings_focus_)].label;
            if (label == "Controllers") {
                lock.unlock();
                open_controllers();
                return;
            }
            if (label == "Check for updates") {
                lock.unlock();
                start_manual_update_check();
                return;
            }
            if (label == "Sign out") {
                settings_confirm_action_ = 1;
                settings_dialog_focus_ = 1;
                return;
            }
            settings_confirm_action_ = 2;
            settings_dialog_focus_ = 1;
        } else {
            apply_cycle_settings_locked(1);
        }
    }
}

}  // namespace xs::tv::app_detail
