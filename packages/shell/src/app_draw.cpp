#include "tv_app.hpp"

namespace xs::tv::app_detail {

bool App::pip_visible_locked(App::Screen screen) const {
    if (screen != Screen::Home && screen != Screen::Library && screen != Screen::Consoles &&
        screen != Screen::GameDetail && screen != Screen::Settings && screen != Screen::Pair) {
        return false;
    }
    if (!session_overlay_ || stream_ == nullptr) return false;
    const bool companion_modal =
        tv_pair_modal_.open || tv_approval_modal_.open || cast_modal_.open || google_cast_modal_.open;
    if (companion_modal || preflight_state_.open) return false;
    if (screen == Screen::Settings &&
        (settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone ||
         rollback_dialog_ || diagnostics_dialog_)) {
        return false;
    }
    if (screen == Screen::Pair && pair_state_.confirm_unpair) return false;
    if ((screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles) &&
        (shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone)) {
        return false;
    }
    return true;
}

void App::draw(App::Screen screen, double t) {
    screens::set_controller_hints(last_input_pad_.load() && last_input_ps_.load(), layout_atomic_.load());
    // Worker finished a cancelled job, or the saved sign-in was rejected: decide where to go.
    if (rejected_.exchange(false)) {
        wipe_companion_state(false);
        stop_google_cast_session(false);
        load_home();  // no token any more -> sign-in screen
        return;
    }
    if (after_cancel_ && worker_.finished()) {
        after_cancel_ = false;
        if (add_account_active_.load(std::memory_order_acquire)) {
            finish_add_account_cancel();
            return;
        }
        bool switch_cancel_pending = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            switch_cancel_pending = account_switch_.consume_cancel_pending();
        }
        if (switch_cancel_pending) {
            finish_account_switch_cancel();
            return;
        }
        application::cancel_background_and_join(
            [this] { begin_background_join(); },
            [this] { finish_worker(); },
            [this] { end_background_join(); });
        stop_stream();
        bool refresh_active_home = false;
        bool restore_prev_switch = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_meta_.clear();
            if (shell_.gamertag.empty()) {
                if (!recoverable_switch_account_id_locked().empty()) {
                    restore_prev_switch = true;
                } else if (const auto *active = application::active_account(roster_);
                           active != nullptr && sign_in_.has_session()) {
                    shell_.gamertag = active->gamertag;
                    shell_.display_name = active->display_name;
                    refresh_active_home = true;
                } else {
                    quit_ = true;  // cancelled before any signed-in start screen existed
                    return;
                }
            }
            if (!restore_prev_switch) {
                screen_ = screen = Screen::Home;
                normalize_shell_focus_locked();
            }
        }
        if (restore_prev_switch) {
            finish_account_switch_cancel();
            return;
        }
        if (refresh_active_home) request_refresh();
    }

    if (screen == Screen::Streaming && menu_open_) {
        const bool coop = settings_.local_coop != 0;
        const bool coop_pending = stream_live_.load(std::memory_order_acquire) && (coop != stream_local_coop_);
        const int hud_mode = std::clamp(settings_.hud, 0, Settings::kHudModeCount - 1);
        int menu_tab = 0;
        int remaining_s = 0;
        screens::SocialListView social_copy;
        AchievementSummary running_ach;
        bool has_running_ach = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            menu_tab = stream_menu_tab_;
            remaining_s = stream_remaining_playtime_s_;
            social_copy = stream_social_view_;
            if (const AchievementSummary *a = find_running_game_achievement_locked()) {
                running_ach = *a;
                has_running_ach = true;
            }
        }
        const bool video_dirty = video_frame_dirty_.exchange(false, std::memory_order_acq_rel);
        const bool changed = !drew_stream_menu_ || drawn_menu_focus_ != menu_focus_ ||
                             drawn_menu_coop_ != coop ||
                             drawn_menu_coop_pending_ != coop_pending ||
                             drawn_menu_hud_mode_ != hud_mode ||
                             drawn_menu_title_ != stream_desc_ || drawn_menu_cloud_ != stream_kind_cloud_ ||
                             drawn_menu_confirm_ != stream_confirm_ ||
                             drawn_menu_confirm_focus_ != stream_dialog_focus_ ||
                             drawn_menu_tab_ != menu_tab ||
                             drawn_menu_social_scroll_ != social_copy.scroll ||
                             drawn_menu_remaining_s_ != remaining_s ||
                             drawn_menu_ach_count_ != social_copy.achievements.size() ||
                             drawn_menu_friends_count_ != social_copy.friends.size() ||
                             drawn_menu_ach_loading_ != social_copy.achievements_loading ||
                             drawn_menu_ach_unavail_ != social_copy.achievements_unavailable ||
                             drawn_menu_friends_loading_ != social_copy.friends_loading ||
                             drawn_menu_friends_unavail_ != social_copy.friends_unavailable ||
                             drawn_menu_tab_bar_focused_ != social_copy.tab_bar_focused ||
                             drawn_menu_pointer_revision_ != pointer_revision_ || video_dirty ||
                             pending_ui_screenshot_;
        if (changed) {
            ui_.begin_frame();
            screens::stream_menu(ui_, menu_focus_, coop, coop_pending, stream_desc_, stream_kind_cloud_,
                                 stream_confirm_, stream_dialog_focus_, remaining_s, menu_tab, &social_copy,
                                 has_running_ach ? &running_ach : nullptr, hud_mode);
            screens::preview_watermark(ui_);
            capture_pending_ui_screenshot(screen);
            SDL_RenderPresent(ui_.renderer());
            drew_stream_menu_ = true;
            drawn_menu_focus_ = menu_focus_;
            drawn_menu_coop_ = coop;
            drawn_menu_coop_pending_ = coop_pending;
            drawn_menu_hud_mode_ = hud_mode;
            drawn_menu_title_ = stream_desc_;
            drawn_menu_cloud_ = stream_kind_cloud_;
            drawn_menu_confirm_ = stream_confirm_;
            drawn_menu_confirm_focus_ = stream_dialog_focus_;
            drawn_menu_tab_ = menu_tab;
            drawn_menu_social_scroll_ = social_copy.scroll;
            drawn_menu_remaining_s_ = remaining_s;
            drawn_menu_ach_count_ = social_copy.achievements.size();
            drawn_menu_friends_count_ = social_copy.friends.size();
            drawn_menu_ach_loading_ = social_copy.achievements_loading;
            drawn_menu_ach_unavail_ = social_copy.achievements_unavailable;
            drawn_menu_friends_loading_ = social_copy.friends_loading;
            drawn_menu_friends_unavail_ = social_copy.friends_unavailable;
            drawn_menu_tab_bar_focused_ = social_copy.tab_bar_focused;
            drawn_menu_pointer_revision_ = pointer_revision_;
            ui::note_stream_overlay_occluded(drew_transparent_, drew_stream_hint_, drawn_pad_lost_,
                                             drew_idle_, drawn_hud_mode_, last_hud_draw_ms_, 0);
            drawn_toast_lines_.clear();
        }
        stream_overlay_dirty_.store(false, std::memory_order_release);
        return;
    }
    drew_stream_menu_ = false;
    if (screen == Screen::Streaming) {
        // Transparent/shell overlay over the hardware video plane. Toast overlay state is
        // cached by the shell event path, so this path never locks m_ or copies vectors per tick.
        const std::vector<std::string> &toast_messages = stream_toast_lines_;
        const bool have_toasts = !toast_messages.empty();
        const bool toast_changed = toast_messages != drawn_toast_lines_;
        int idle = stream_idle_kick_;
        if (idle) {
            const bool video_dirty = video_frame_dirty_.exchange(false, std::memory_order_acq_rel);
            if (idle != drew_idle_ || pending_ui_screenshot_ || toast_changed || video_dirty) {
                ui_.begin_frame();
                screens::idle_warning(ui_, idle);
                if (have_toasts) screens::toast_overlay(ui_, toast_messages, false);
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                stream_non_menu_present_seq_.fetch_add(1, std::memory_order_acq_rel);
                ui::note_stream_overlay_occluded(drew_transparent_, drew_stream_hint_, drawn_pad_lost_,
                                                 drew_idle_, drawn_hud_mode_, last_hud_draw_ms_, idle);
                drawn_toast_lines_ = toast_messages;
            }
            stream_overlay_dirty_.store(false, std::memory_order_release);
            return;
        }
        drew_idle_ = 0;
        const bool pad_lost = stream_pad_lost_overlay_.load(std::memory_order_acquire);
        const bool pad_pointer_changed = drawn_pad_lost_pointer_revision_ != pointer_revision_;
        const ui::StreamPadLostDrawDecision pad_draw = ui::evaluate_pad_lost_draw(
            pad_lost, drawn_pad_lost_, drew_stream_hint_, pending_ui_screenshot_ != nullptr,
            toast_changed, pad_pointer_changed);
        if (pad_lost) {
            const bool video_dirty = video_frame_dirty_.exchange(false, std::memory_order_acq_rel);
            if (pad_draw.draw_overlay || video_dirty) {
                ui_.begin_frame();
                screens::controller_disconnected_overlay(ui_, last_input_pad_.load() && last_input_ps_.load());
                if (have_toasts) screens::toast_overlay(ui_, toast_messages, false);
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                stream_non_menu_present_seq_.fetch_add(1, std::memory_order_acq_rel);
                drawn_pad_lost_ = pad_draw.next_drew_pad_lost;
                drawn_pad_lost_pointer_revision_ = pointer_revision_;
                drew_transparent_ = pad_draw.next_drew_transparent;
                drew_stream_hint_ = pad_draw.next_drew_stream_hint;
                drawn_hud_mode_ = 0;
                last_hud_draw_ms_ = 0;
                drawn_toast_lines_ = toast_messages;
            }
            stream_overlay_dirty_.store(false, std::memory_order_release);
            return;
        }
        const bool clearing_pad_lost = pad_draw.clearing;
        if (clearing_pad_lost) {
            drawn_pad_lost_ = pad_draw.next_drew_pad_lost;
            drew_stream_hint_ = pad_draw.next_drew_stream_hint;
        }
        const bool ext_display = platform_.external_display_active();
        const auto now = std::chrono::steady_clock::now();
        const int64_t now_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        const bool active_hint = !ext_display && !have_toasts && !stream_hint_suppressed() &&
                                 stream_started_.time_since_epoch().count() != 0 &&
                                 now - stream_started_ < std::chrono::seconds(6);
        const int hud_mode = std::clamp(settings_.hud, 0, Settings::kHudModeCount - 1);
        const bool hud_refresh_due =
            hud_mode > 0 && application::hud_next_deadline_ms(true, now_ms, last_hud_draw_ms_) == 0;
        const bool overlay_dirty = stream_overlay_dirty_.exchange(false, std::memory_order_acq_rel);
        const bool video_dirty = video_frame_dirty_.exchange(false, std::memory_order_acq_rel);
        const bool ext_pointer_changed = ext_display && (drawn_ext_pointer_revision_ != pointer_revision_);
        const bool need_draw = !drew_transparent_ || clearing_pad_lost || toast_changed ||
                               (ext_display != drew_external_display_) || ext_pointer_changed ||
                               (active_hint != drew_stream_hint_) || (hud_mode != drawn_hud_mode_) ||
                               hud_refresh_due || overlay_dirty || video_dirty || pending_ui_screenshot_;
        if (need_draw) {
            ui_.begin_frame();
            if (ext_display) {
                screens::ExternalDisplayControllerView ev;
                ev.title = stream_desc_;
                screens::external_display_controller_surface(ui_, ev);
            } else {
                ui_.clear({0, 0, 0, 0});
                if (active_hint) {
                    screens::stream_hint(ui_, "Hold View + Menu for Guide");
                }
            }
            if (hud_mode > 0) {
                StreamStats stats = stream_adapter_.stats_snapshot();
                if (stats.requested_width == 0)
                    stats.requested_width = static_cast<uint32_t>(std::max(0, stream_width_.load()));
                if (stats.requested_height == 0)
                    stats.requested_height = static_cast<uint32_t>(std::max(0, stream_height_.load()));
                hud_sampler_.update(now_ms, stats.video_frames, stats.video_bytes);
                const double elapsed_s =
                    stream_started_.time_since_epoch().count() != 0
                        ? std::chrono::duration<double>(now - stream_started_).count()
                        : 0.0;
                const application::StreamHudSample hud_sample = application::make_stream_hud_sample(
                    stats, elapsed_s, hud_sampler_.recent_bitrate_kbps);
                (void)hud_history_.push_if_due(
                    clock_.monotonic_ms(), hud_sample,
                    hud_refresh_due ? 950 : application::StreamHudHistory::kSampleIntervalMs);
                const application::StreamHudView hud_view = application::format_stream_hud(
                    stats, elapsed_s, hud_sampler_.recent_fps, hud_mode, hud_sampler_.recent_bitrate_kbps);
                screens::stream_hud(ui_, hud_view, hud_mode >= 2 ? &hud_history_ : nullptr);
                last_hud_draw_ms_ = now_ms;
            } else {
                last_hud_draw_ms_ = 0;
            }
            if (have_toasts) screens::toast_overlay(ui_, toast_messages, false);
            screens::preview_watermark(ui_);
            if (stream_overlay_hook_) stream_overlay_hook_(ui_.renderer());
            capture_pending_ui_screenshot(screen);
            SDL_RenderPresent(ui_.renderer());
            stream_non_menu_present_seq_.fetch_add(1, std::memory_order_acq_rel);
            drew_transparent_ = true;
            drew_external_display_ = ext_display;
            drawn_ext_pointer_revision_ = pointer_revision_;
            drew_stream_hint_ = active_hint;
            drawn_hud_mode_ = hud_mode;
            drawn_toast_lines_ = toast_messages;
        }
        return;
    }
    drew_transparent_ = false;
    drew_external_display_ = false;
    drawn_hud_mode_ = 0;
    last_hud_draw_ms_ = 0;
    ui_.begin_frame();
    std::unique_lock<std::mutex> lock(m_);
    bool pip_active = session_overlay_ && stream_ != nullptr;
    bool pip_live = pip_live_;
    bool pip_paused = pip_paused_;
    const bool companion_modal =
        tv_pair_modal_.open || tv_approval_modal_.open || cast_modal_.open || google_cast_modal_.open;
    const bool shell_modal = shell_.overlay != screens::Overlay::None ||
                             shell_.confirm != screens::kConfirmNone || companion_modal;
    bool pip_modal = pip_active &&
                     (companion_modal ||
                      (screen == Screen::Settings &&
                       (settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone ||
                        rollback_dialog_ || diagnostics_dialog_)) ||
                      (screen == Screen::Pair && pair_state_.confirm_unpair) ||
                      ((screen == Screen::Home || screen == Screen::Library ||
                        screen == Screen::Consoles) && shell_modal));
    std::vector<std::string> toast_messages;
    if (toast_visible_locked()) {
        for (const auto &entry : toasts_.entries()) toast_messages.push_back(entry.text);
    }
    const int toast_height = screens::toast_overlay_height(ui_, toast_messages, pip_active);
    std::string pip_title = stream_desc_;
    if (clear_art_textures_pending_.exchange(false, std::memory_order_acq_rel)) {
        prev_hero_tex_ = nullptr;
        cur_hero_tex_ = nullptr;
        home_.prev_hero_art = nullptr;
        home_.hero_blend = 1.0f;
        motion_.reset_for_streaming();
        for (auto &[k, tex] : art_tex_) {
            if (tex) SDL_DestroyTexture(tex);
        }
        art_tex_.clear();
        art_order_.clear();
        refresh_art_pointers_locked();
        art_hash_valid_ = false;
        art_req_dirty_.store(true, std::memory_order_release);
    }
    if (avatar_dirty_) {
        std::string bytes = avatar_bytes_;
        avatar_dirty_ = false;
        lock.unlock();
        SDL_Texture *loaded = bytes.empty() ? nullptr : ui_.load_image(bytes, true);
        lock.lock();
        if (avatar_dirty_) {
            if (loaded) SDL_DestroyTexture(loaded);
        } else {
            if (avatar_) SDL_DestroyTexture(avatar_);
            avatar_ = loaded;
        }
    }
    shell_.avatar = avatar_;
    const auto pad_draw_snapshot = active_input_snapshot();
    shell_.pad_present = pad_draw_snapshot.pad_present;
    shell_.pad_name = pad_draw_snapshot.pad_name;
    shell_.hint_pad = last_input_pad_.load() && pad_draw_snapshot.pad_present;
    shell_.suppress_hints = preflight_state_.open || companion_modal;
    if (companion_modal ||
        (preflight_state_.open &&
         (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
          screen == Screen::GameDetail))) {
        ui_.set_hover_enabled(false);
    }
    shell_.session_active = session_overlay_;
    ui_.set_form_factor(platform_.capabilities().form_factor);
    ui_.set_touch_mode(platform_.capabilities().form_factor != ports::FormFactor::Tv &&
                       touch_input_mode_.load(std::memory_order_acquire));
    shell_.portable_shell = ports::is_portable_form_factor(platform_.capabilities().form_factor);
    shell_.show_back_button = shell_.portable_shell &&
                              (screen == Screen::Library || screen == Screen::Consoles ||
                               screen == Screen::GameDetail);
    const bool entering_detail =
        screen == Screen::GameDetail && motion_.last_screen_id != static_cast<int>(Screen::GameDetail);
    if (entering_detail) motion_.note_detail_enter(t);
    motion_.note_screen(static_cast<int>(screen));
    int overlay_kind = 0;
    if (screen == Screen::Settings) overlay_kind = 3;
    else if (shell_.overlay == screens::Overlay::Guide) overlay_kind = 1;
    else if (shell_.overlay == screens::Overlay::Profile) overlay_kind = 2;
    motion_.note_overlay(overlay_kind, t);
    if (screen == Screen::Home) {
        const std::string hero_pid = home_hero_product_id_locked();
        SDL_Texture *next_hero = hero_pid.empty() ? nullptr : art_texture(hero_pid, true);
        if (next_hero != cur_hero_tex_) {
            if (cur_hero_tex_ && next_hero && motion_.is_fluid(t)) {
                prev_hero_tex_ = cur_hero_tex_;
            } else {
                prev_hero_tex_ = nullptr;
            }
            cur_hero_tex_ = next_hero;
            motion_.note_hero(reinterpret_cast<uintptr_t>(next_hero), t);
        }
        const float hp = motion_.hero_progress(t);
        if (hp >= 0.999f) prev_hero_tex_ = nullptr;
        home_.prev_hero_art = prev_hero_tex_;
        home_.hero_blend = hp;
        const int focus_token = home_.focus == -4 ? (10000 + home_.lower_focus) : home_.focus;
        motion_.note_focus(focus_token, t);
    } else if (screen == Screen::Library) {
        const int focus_token = library_.focus == screens::kLibraryFocusFilters
                                    ? (20000 + library_.filter_cursor)
                                    : library_.focus;
        motion_.note_focus(focus_token, t);
    } else if (screen == Screen::Consoles) {
        motion_.note_focus(consoles_view_.focus, t);
    } else if (screen == Screen::GameDetail) {
        motion_.note_focus(detail_.focus, t);
    }
    switch (screen) {
        case Screen::BootIntro: {
            const double now_s = static_cast<double>(
                                     std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count()) /
                                 1000000.0;
            const double elapsed = boot_intro_.elapsed(now_s);
            lock.unlock();
            screens::boot_intro(ui_, elapsed, kPreviewBuild);
            break;
        }
        case Screen::SignIn: {
            screens::SignIn s = signin_;
            const auto caps = platform_.capabilities();
            s.can_open_browser = ports::can_open_signin_in_browser(caps, s.code);
            s.can_cancel = account_switch_.can_cancel_signin(
                add_account_active_.load(std::memory_order_acquire), roster_);
            s.portable_form_factor = ports::is_portable_form_factor(caps.form_factor);
            s.hint_pad = shell_.hint_pad;
            s.focus = application::normalize_signin_focus(s.focus, s.can_open_browser, s.can_cancel);
            s.seconds_left = std::max(
                0.0, std::chrono::duration<double>(code_deadline_ - std::chrono::steady_clock::now()).count());
            const bool modal_over = diagnostics_dialog_ || shell_.confirm == screens::kConfirmQuit;
            lock.unlock();
            if (modal_over) ui_.set_hover_enabled(false);
            screens::sign_in(ui_, s, t);
            break;
        }
        case Screen::Busy: {
            std::string title = busy_title_, detail = busy_detail_;
            bool show_log = busy_show_log_;
            screens::BusyContext ctx;
            if (!busy_meta_.hero_product_id.empty()) {
                ctx.hero_art = art_texture(busy_meta_.hero_product_id, true);
                if (!ctx.hero_art) ctx.hero_art = art_texture(busy_meta_.hero_product_id, false);
            }
            ctx.display_name = busy_meta_.display_name;
            ctx.queue_detail = busy_meta_.queue_detail;
            ctx.is_remote_play = busy_meta_.is_remote_play;
            ctx.console_type = busy_meta_.console_type;
            ctx.fluid = motion_.is_fluid(t);
            ctx.motion_tier = motion_.tier;
            ctx.hint_pad = shell_.hint_pad;
            ctx.remaining_playtime_seconds = stream_remaining_playtime_s_;
            ctx.guide_focused = true;
            const ui::LaunchProgress progress =
                ui::evaluate_launch_progress(ctx.is_remote_play, title, detail, ctx.queue_detail);
            ctx.progress = launch_progress_.sample(progress, t, ctx.fluid);
            ctx.step_index = progress.step_index;
            ctx.step_count = progress.step_count;
            lock.unlock();
            screens::busy(ui_, title, detail, t,
                          show_log ? ports::log_tail(10) : std::vector<std::string>{},
                          &ctx);
            break;
        }
        case Screen::Home: {
            home_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
            home_.loading = startup_refreshing_ && home_.titles.empty() && home_.consoles.empty();
            // Draw directly from home_ under the lock: copying thousands of titles each frame is costly.
            screens::home(ui_, home_, shell_, pip_active, &motion_, t);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Library: {
            library_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
            library_.loading = startup_refreshing_ && all_titles_.empty();
            screens::library(ui_, library_, shell_, pip_active, &motion_, t);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Consoles: {
            consoles_view_.loading = startup_refreshing_ && consoles_.empty();
            consoles_view_.supports_google_cast = google_cast_enabled();
            if (!consoles_view_.supports_google_cast) consoles_view_.cast_subfocus = false;
            screens::consoles(ui_, consoles_view_, shell_, pip_active, &motion_, t);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::GameDetail: {
            detail_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
            detail_.loading = !detail_.tile.meta_loaded && detail_.tile.name.empty() &&
                              detail_.tile.description.empty() && !detail_.tile.product_id.empty() &&
                              art_.is_meta_pending(detail_.tile.product_id);
            detail_.pad_present = shell_.pad_present;
            detail_.pad_name = shell_.pad_name;
            detail_.hint_pad = shell_.hint_pad;
            detail_.suppress_hints = preflight_state_.open || companion_modal;
            detail_.supports_google_cast = google_cast_enabled();
            detail_.focus = screens::detail_layout::normalize_focus(
                detail_.focus, detail_game_.cloud_playable, detail_.supports_google_cast);
            screens::game_detail(ui_, detail_, &motion_, t, &shell_);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Settings: {
            screens::SettingsState sv;
            sv.focus = settings_focus_;
            sv.category = settings_category_;
            sv.category_focus = settings_category_focus_;
            sv.editing = settings_editing_ && !settings_category_focus_;
            sv.confirm_action = settings_confirm_action_;
            sv.dialog_focus = settings_dialog_focus_;
            sv.pip = pip_active;
            sv.hint_pad = shell_.hint_pad;
            sv.update_dialog = update_dialog_;
            sv.update_dialog_focus = update_dialog_focus_;
            sv.update_latest_version = update_latest_version_;
            sv.update_dialog_url = update_dialog_url_;
            sv.update_release_notes = update_release_notes_;
            sv.supports_store_update = platform_.capabilities().supports_store_update;
            sv.supports_browser_open = platform_.capabilities().supports_browser_open;
            sv.rollback_dialog = rollback_dialog_;
            sv.rollback_dialog_focus = rollback_dialog_focus_;
            sv.rollback_version = rollback_version_;
            sv.rollback_platform = platform_.platform_id();
            sv.rollback_browser_error = rollback_browser_error_;
            sv.diagnostics_dialog = diagnostics_dialog_;
            sv.diagnostics_text = diagnostics_card_text_;
            sv.toast_height = toast_height;
            sv.scroll_px = settings_scroll_px_;
            sv.touch_scroll_active = settings_touch_scroll_active_;
            screens::settings(ui_, settings_rows_, sv, &home_, &shell_, t, &motion_);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Pair: {
            screens::PairState p = pair_state_;
            p.pad_present = pad_draw_snapshot.pad_present;
            p.pad_name = pad_draw_snapshot.pad_name;
            p.hint_pad = last_input_pad_.load() && pad_draw_snapshot.pad_present;
            p.show_back_button = shell_.portable_shell;
            p.supports_phone_controller = companion_sender_enabled();
            p.external_modal = companion_modal;
            if (!last_pad_test_label_.empty() && last_pad_test_ms_ > 0) {
                const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count();
                p.last_button = last_pad_test_label_;
                p.last_button_age_s = std::max(0.0, static_cast<double>(now_ms - last_pad_test_ms_) / 1000.0);
            }
            const int active_slot = last_pad_pressed_slot_.load(std::memory_order_acquire);
            std::vector<std::string> pad_connected;
            for (int i = 0; i < 4; i++)
                if ((pad_draw_snapshot.pads_mask & (1u << i)) &&
                    !pad_draw_snapshot.pad_names[static_cast<size_t>(i)].empty()) {
                    // The status card describes one controller: the active one, or the first.
                    if (i == active_slot) p.last_button_row = static_cast<int>(pad_connected.size());
                    if (i == active_slot || pad_connected.empty())
                        p.pad_playstation = pad_draw_snapshot.playstation[static_cast<size_t>(i)];
                    pad_connected.push_back(pad_draw_snapshot.pad_names[static_cast<size_t>(i)]);
                }
            std::vector<std::string> bt_connected;
            for (const auto &d : p.paired)
                if (d.connected) bt_connected.push_back(d.name);
            p.connected = application::merge_connected_controllers(pad_connected, bt_connected);
            lock.unlock();
            if (p.supports_phone_controller && companion_) {
                p.phone_controller_paired_count = static_cast<int>(companion_->paired_tvs().size());
            }
            screens::pairing(ui_, p, pip_active);
            break;
        }
        case Screen::Error: {
            std::string title = err_title_, msg = err_msg_, ok_label = err_ok_label_, alt_label = err_alt_label_;
            const int focus = application::normalize_error_focus(err_focus_, !alt_label.empty());
            bool show_log = err_show_log_;
            const bool modal_over = diagnostics_dialog_ || shell_.confirm == screens::kConfirmQuit;
            lock.unlock();
            if (modal_over) ui_.set_hover_enabled(false);
            screens::error(ui_, title, msg, show_log ? ports::log_tail(8) : std::vector<std::string>{},
                           ok_label.c_str(), alt_label.empty() ? nullptr : alt_label.c_str(), focus);
            break;
        }
        case Screen::CompanionController: {
            screens::CompanionControllerView cv;
            cv.tv_label = companion_ctrl_.tv_label;
            cv.confirm_open = companion_ctrl_.confirm_open;
            cv.confirm_focus = companion_ctrl_.confirm_focus;
            lock.unlock();
            if (cv.confirm_open) ui_.set_hover_enabled(false);
            screens::companion_controller_surface(ui_, cv);
            if (stream_overlay_hook_) stream_overlay_hook_(ui_.renderer());
            if (cv.confirm_open) {
                ui_.set_hover_enabled(true);
                screens::companion_controller_confirm_modal(ui_, cv);
            }
            screens::preview_watermark(ui_);
            capture_pending_ui_screenshot(screen);
            SDL_RenderPresent(ui_.renderer());
            if (!cv.confirm_open) {
                controller_non_confirm_present_seq_.fetch_add(1, std::memory_order_acq_rel);
            }
            return;
        }
        case Screen::GoogleCastController: {
            screens::GoogleCastControllerView gv;
            gv.device_name = google_cast_ctrl_.device_name;
            gv.title = google_cast_ctrl_.title;
            gv.input_route = google_cast_ctrl_.input_route;
            gv.idle_warning_seconds = google_cast_ctrl_.idle_warning_seconds;
            gv.confirm_open = google_cast_ctrl_.confirm_open;
            gv.confirm_focus = google_cast_ctrl_.confirm_focus;
            lock.unlock();
            if (gv.confirm_open) ui_.set_hover_enabled(false);
            screens::google_cast_controller_surface(ui_, gv);
            if (stream_overlay_hook_) stream_overlay_hook_(ui_.renderer());
            if (gv.confirm_open) {
                ui_.set_hover_enabled(true);
                screens::google_cast_controller_confirm_modal(ui_, gv);
            }
            screens::preview_watermark(ui_);
            capture_pending_ui_screenshot(screen);
            SDL_RenderPresent(ui_.renderer());
            if (!gv.confirm_open) {
                google_cast_non_confirm_present_seq_.fetch_add(1, std::memory_order_acq_rel);
            }
            return;
        }
        case Screen::Streaming:
            break;
    }
    bool draw_preflight = false;
    int preflight_focus = 0;
    bool preflight_hint_pad = false;
    bool draw_shell_diag = false;
    std::string shell_diag_text;
    bool draw_shell_quit = false;
    int shell_quit_focus = 1;
    screens::TvCompanionPairState tv_pair_copy;
    screens::TvApprovalModalState tv_approval_copy;
    screens::CastModalState cast_copy;
    screens::GoogleCastModalState google_cast_copy;
    if (lock.owns_lock()) {
        draw_preflight = preflight_state_.open;
        preflight_focus = preflight_state_.focus;
        preflight_hint_pad = shell_.hint_pad;
        if (screen == Screen::SignIn || screen == Screen::Error) {
            draw_shell_diag = diagnostics_dialog_;
            if (draw_shell_diag) shell_diag_text = diagnostics_card_text_;
            draw_shell_quit = !draw_shell_diag && shell_.confirm == screens::kConfirmQuit;
            shell_quit_focus = shell_.dialog_focus;
        }
        if (tv_pair_modal_.open) tv_pair_copy = tv_pair_modal_;
        if (tv_approval_modal_.open) tv_approval_copy = tv_approval_modal_;
        if (cast_modal_.open) cast_copy = cast_modal_;
        if (google_cast_modal_.open) google_cast_copy = google_cast_modal_;
        lock.unlock();
    } else {
        std::lock_guard<std::mutex> relock(m_);
        draw_preflight = preflight_state_.open;
        preflight_focus = preflight_state_.focus;
        preflight_hint_pad = shell_.hint_pad;
        if (screen == Screen::SignIn || screen == Screen::Error) {
            draw_shell_diag = diagnostics_dialog_;
            if (draw_shell_diag) shell_diag_text = diagnostics_card_text_;
            draw_shell_quit = !draw_shell_diag && shell_.confirm == screens::kConfirmQuit;
            shell_quit_focus = shell_.dialog_focus;
        }
        if (tv_pair_modal_.open) tv_pair_copy = tv_pair_modal_;
        if (tv_approval_modal_.open) tv_approval_copy = tv_approval_modal_;
        if (cast_modal_.open) cast_copy = cast_modal_;
        if (google_cast_modal_.open) google_cast_copy = google_cast_modal_;
    }
    if (tv_approval_copy.open) {
        ui_.set_hover_enabled(true);
        screens::companion_tv_approval_modal(ui_, tv_approval_copy, t);
    } else if (tv_pair_copy.open) {
        ui_.set_hover_enabled(true);
        screens::companion_tv_pair_modal(ui_, tv_pair_copy, t);
    } else if (cast_copy.open) {
        ui_.set_hover_enabled(true);
        screens::companion_cast_modal(ui_, cast_copy, t);
    } else if (google_cast_copy.open) {
        ui_.set_hover_enabled(true);
        screens::google_cast_picker_modal(ui_, google_cast_copy, t);
    } else if (draw_shell_diag) {
        ui_.set_hover_enabled(true);
        screens::diagnostics_modal(ui_, shell_diag_text, t);
    } else if (draw_shell_quit) {
        ui_.set_hover_enabled(true);
        screens::quit_confirm_modal(ui_, shell_quit_focus, false);
    } else if (draw_preflight &&
               (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
                screen == Screen::GameDetail)) {
        ui_.set_hover_enabled(true);
        screens::controller_preflight_modal(ui_, preflight_focus, preflight_hint_pad);
    }
    if (pip_active && !pip_modal && !draw_preflight && !tv_approval_copy.open && !tv_pair_copy.open &&
        !cast_copy.open && !google_cast_copy.open &&
        (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
         screen == Screen::GameDetail || screen == Screen::Settings || screen == Screen::Pair))
        screens::pip_overlay(ui_, pip_title, pip_live, pip_paused);
    if (screen != Screen::BootIntro && !toast_messages.empty()) screens::toast_overlay(ui_, toast_messages, pip_active);
    if (screen != Screen::BootIntro) screens::preview_watermark(ui_);
    capture_pending_ui_screenshot(screen);
    SDL_RenderPresent(ui_.renderer());
}

}  // namespace xs::tv::app_detail
