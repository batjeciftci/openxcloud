#include "app/tv/tv_app.hpp"

namespace xs::tv::app_detail {

void App::draw(App::Screen screen, double t) {
    screens::set_controller_hints(last_input_pad_.load() && last_input_ps_.load(), layout_atomic_.load());
    // Worker finished a cancelled job, or the saved sign-in was rejected: decide where to go.
    if (rejected_.exchange(false)) {
        load_home();  // no token any more -> sign-in screen
        return;
    }
    if (after_cancel_ && job_finished_) {
        after_cancel_ = false;
        application::cancel_background_and_join(
            [this] { begin_background_join(); },
            [this] { finish_worker(); },
            [this] { end_background_join(); });
        stop_stream();
        std::lock_guard<std::mutex> lock(m_);
        if (shell_.gamertag.empty()) {
            quit_ = true;  // cancelled before the start screen ever loaded
            return;
        }
        screen_ = screen = Screen::Home;
        normalize_shell_focus_locked();
    }

    if (screen == Screen::Streaming && menu_open_) {
        const bool hud = settings_.hud != 0;
        const bool logs = settings_.logs != 0;
        const bool coop = settings_.local_coop != 0;
        const bool coop_pending = stream_live_.load(std::memory_order_acquire) && (coop != stream_local_coop_);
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
        const bool changed = !drew_stream_menu_ || drawn_menu_focus_ != menu_focus_ ||
                             drawn_menu_hud_ != hud || drawn_menu_logs_ != logs || drawn_menu_coop_ != coop ||
                             drawn_menu_coop_pending_ != coop_pending ||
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
                             drawn_menu_pointer_revision_ != pointer_revision_ || pending_ui_screenshot_;
        if (changed) {
            ui_.begin_frame();
            screens::stream_menu(ui_, menu_focus_, hud, logs, coop, coop_pending, stream_desc_, stream_kind_cloud_,
                                 stream_confirm_, stream_dialog_focus_, remaining_s, menu_tab, &social_copy,
                                 has_running_ach ? &running_ach : nullptr);
            screens::preview_watermark(ui_);
            capture_pending_ui_screenshot(screen);
            SDL_RenderPresent(ui_.renderer());
            drew_stream_menu_ = true;
            drawn_menu_focus_ = menu_focus_;
            drawn_menu_hud_ = hud;
            drawn_menu_logs_ = logs;
            drawn_menu_coop_ = coop;
            drawn_menu_coop_pending_ = coop_pending;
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
            drew_transparent_ = false;
            drew_stream_hint_ = false;
            drew_hud_ = false;
            drew_log_ = false;
            drew_idle_ = 0;
            drawn_toast_lines_.clear();
        }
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
            if (idle != drew_idle_ || pending_ui_screenshot_ || toast_changed) {
                ui_.begin_frame();
                screens::idle_warning(ui_, idle);
                if (have_toasts) screens::toast_overlay(ui_, toast_messages, false);
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                drew_idle_ = idle;
                drew_transparent_ = false;
                drew_hud_ = false;
                drew_log_ = false;
                drawn_toast_lines_ = toast_messages;
            }
            return;
        }
        drew_idle_ = 0;
        const bool pad_lost = stream_pad_lost_overlay_.load(std::memory_order_acquire);
        const bool pad_pointer_changed = drawn_pad_lost_pointer_revision_ != pointer_revision_;
        const ui::StreamPadLostDrawDecision pad_draw = ui::evaluate_pad_lost_draw(
            pad_lost, drawn_pad_lost_, drew_stream_hint_, pending_ui_screenshot_ != nullptr,
            toast_changed, pad_pointer_changed);
        if (pad_lost) {
            if (pad_draw.draw_overlay) {
                ui_.begin_frame();
                screens::controller_disconnected_overlay(ui_, last_input_pad_.load() && last_input_ps_.load());
                if (have_toasts) screens::toast_overlay(ui_, toast_messages, false);
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                drawn_pad_lost_ = pad_draw.next_drew_pad_lost;
                drawn_pad_lost_pointer_revision_ = pointer_revision_;
                drew_transparent_ = pad_draw.next_drew_transparent;
                drew_stream_hint_ = pad_draw.next_drew_stream_hint;
                drew_hud_ = false;
                drew_log_ = false;
                drawn_toast_lines_ = toast_messages;
            }
            return;
        }
        const bool clearing_pad_lost = pad_draw.clearing;
        if (clearing_pad_lost) {
            drawn_pad_lost_ = pad_draw.next_drew_pad_lost;
            drew_stream_hint_ = pad_draw.next_drew_stream_hint;
        }
        bool want_hud = settings_.hud != 0;
        bool want_logs = settings_.logs != 0;
        if (!want_hud && !want_logs && !have_toasts) {
            auto now = std::chrono::steady_clock::now();
            bool active_hint = stream_started_.time_since_epoch().count() != 0 &&
                               now - stream_started_ < std::chrono::seconds(6);
            if (active_hint) {
                if (!drew_stream_hint_ || clearing_pad_lost || pending_ui_screenshot_ ||
                    !drawn_toast_lines_.empty()) {
                    ui_.begin_frame();
                    ui_.clear({0, 0, 0, 0});
                    screens::stream_hint(ui_, "EXIT / hold Guide: menu");
                    screens::preview_watermark(ui_);
                    capture_pending_ui_screenshot(screen);
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                    drew_stream_hint_ = true;
                    drawn_toast_lines_.clear();
                }
                return;
            }
            if (drew_stream_hint_ || clearing_pad_lost) {
                ui_.begin_frame();
                ui_.clear({0, 0, 0, 0});
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
                drew_stream_hint_ = false;
                drawn_toast_lines_.clear();
                return;
            }
            if (drew_hud_ || drew_log_ || !drawn_toast_lines_.empty()) {
                ui_.begin_frame();
                ui_.clear({0, 0, 0, 0});
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
                drew_hud_ = drew_log_ = false;
                drawn_hud_lines_.clear();
                drawn_log_lines_.clear();
                drawn_toast_lines_.clear();
                return;
            }
            if (pending_ui_screenshot_) {
                ui_.begin_frame();
                ui_.clear({0, 0, 0, 0});
                screens::preview_watermark(ui_);
                capture_pending_ui_screenshot(screen);
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
                drew_stream_hint_ = false;
                drew_hud_ = drew_log_ = false;
                drawn_toast_lines_.clear();
                return;
            }
            if (!drew_transparent_) {
                ui_.begin_frame();
                ui_.clear({0, 0, 0, 0});
                screens::preview_watermark(ui_);
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
                drawn_toast_lines_.clear();
            }
            return;
        }
        auto now = std::chrono::steady_clock::now();
        if (want_hud && (last_hud_.time_since_epoch().count() == 0 ||
                         now - last_hud_ >= std::chrono::milliseconds(400))) {
            update_hud();
            last_hud_ = now;
        }
        std::vector<std::string> fresh_logs;
        const std::vector<std::string> *logs = &drawn_log_lines_;
        bool logs_refreshed = false;
        if (want_logs) {
            if (!drew_log_ || last_logs_.time_since_epoch().count() == 0 ||
                now - last_logs_ >= std::chrono::milliseconds(200)) {
                fresh_logs = ports::log_tail(9);
                last_logs_ = now;
                logs = &fresh_logs;
                logs_refreshed = true;
            }
        }
        bool hud_changed = want_hud && hud_lines_ != drawn_hud_lines_;
        bool logs_changed = want_logs && logs_refreshed && fresh_logs != drawn_log_lines_;
        bool clearing = clearing_pad_lost || drew_stream_hint_ || (drew_hud_ && !want_hud) ||
                        (drew_log_ && !want_logs);
        bool first_overlay = !drew_transparent_ || ((want_hud || want_logs) && !drew_hud_ && !drew_log_);
        if (hud_changed || logs_changed || toast_changed || clearing || first_overlay || pending_ui_screenshot_) {
            ui_.begin_frame();
            ui_.clear({0, 0, 0, 0});
            if (want_hud && !hud_lines_.empty()) screens::hud(ui_, hud_lines_);
            if (want_logs && !logs->empty()) screens::log_overlay(ui_, *logs);
            if (have_toasts) screens::toast_overlay(ui_, toast_messages, false);
            screens::preview_watermark(ui_);
            capture_pending_ui_screenshot(screen);
            SDL_RenderPresent(ui_.renderer());
            drew_transparent_ = true;
            drew_stream_hint_ = false;
            drew_hud_ = want_hud;
            drew_log_ = want_logs;
            drawn_hud_lines_ = want_hud ? hud_lines_ : std::vector<std::string>{};
            drawn_log_lines_ = want_logs ? *logs : std::vector<std::string>{};
            drawn_toast_lines_ = toast_messages;
        }
        return;
    }
    drew_transparent_ = false;
    ui_.begin_frame();
    std::unique_lock<std::mutex> lock(m_);
    bool pip_active = session_overlay_ && stream_ != nullptr;
    bool pip_live = pip_live_;
    bool pip_paused = pip_paused_;
    const bool shell_modal = shell_.overlay != screens::Overlay::None ||
                             shell_.confirm != screens::kConfirmNone;
    bool pip_modal = pip_active &&
                     ((screen == Screen::Settings &&
                       (settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone)) ||
                      (screen == Screen::Pair && pair_state_.confirm_unpair) ||
                      ((screen == Screen::Home || screen == Screen::Library ||
                        screen == Screen::Consoles) && shell_modal));
    std::vector<std::string> toast_messages;
    if (toast_visible_locked()) {
        for (const auto &entry : toasts_.entries()) toast_messages.push_back(entry.text);
    }
    const int toast_height = screens::toast_overlay_height(ui_, toast_messages, pip_active);
    std::string pip_title = stream_desc_;
    if (avatar_dirty_) {
        std::string bytes = std::move(avatar_bytes_);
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
    shell_.suppress_hints = preflight_state_.open;
    if (preflight_state_.open &&
        (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
         screen == Screen::GameDetail)) {
        ui_.set_hover_enabled(false);
    }
    shell_.session_active = session_overlay_;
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
            s.seconds_left = std::max(
                0.0, std::chrono::duration<double>(code_deadline_ - std::chrono::steady_clock::now()).count());
            lock.unlock();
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
            ctx.hint_pad = shell_.hint_pad;
            const ui::LaunchProgress progress =
                ui::evaluate_launch_progress(ctx.is_remote_play, title, detail, ctx.queue_detail);
            ctx.progress = progress.progress;
            ctx.step_index = progress.step_index;
            ctx.step_count = progress.step_count;
            const bool has_ctx = ctx.hero_art || !ctx.display_name.empty() || !ctx.queue_detail.empty() ||
                                 ctx.is_remote_play;
            lock.unlock();
            screens::busy(ui_, title, detail, t,
                          show_log ? ports::log_tail(10) : std::vector<std::string>{},
                          has_ctx ? &ctx : nullptr);
            break;
        }
        case Screen::Home: {
            home_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
            // Draw directly from home_ under the lock: copying thousands of titles each frame is costly.
            screens::home(ui_, home_, shell_, pip_active, &motion_, t);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Library: {
            library_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
            screens::library(ui_, library_, shell_, pip_active, &motion_, t);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Consoles: {
            screens::consoles(ui_, consoles_view_, shell_, pip_active, &motion_, t);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::GameDetail: {
            detail_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
            detail_.pad_present = shell_.pad_present;
            detail_.pad_name = shell_.pad_name;
            detail_.hint_pad = shell_.hint_pad;
            detail_.suppress_hints = preflight_state_.open;
            screens::game_detail(ui_, detail_, &motion_, t, &shell_);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Settings: {
            screens::SettingsState sv;
            sv.focus = settings_focus_;
            sv.category = settings_category_;
            sv.category_focus = settings_category_focus_;
            sv.confirm_action = settings_confirm_action_;
            sv.dialog_focus = settings_dialog_focus_;
            sv.pip = pip_active;
            sv.hint_pad = shell_.hint_pad;
            sv.update_dialog = update_dialog_;
            sv.update_dialog_focus = update_dialog_focus_;
            sv.update_latest_version = update_latest_version_;
            sv.update_dialog_url = update_dialog_url_;
            sv.supports_store_update = platform_.capabilities().supports_store_update;
            sv.toast_height = toast_height;
            screens::settings(ui_, settings_rows_, sv, &home_, &shell_, t, &motion_);
            motion_.had_active = motion_.active(t);
            break;
        }
        case Screen::Pair: {
            screens::PairState p = pair_state_;
            p.pad_present = pad_draw_snapshot.pad_present;
            p.pad_playstation = last_input_ps_.load(std::memory_order_acquire);
            p.pad_name = pad_draw_snapshot.pad_name;
            p.hint_pad = last_input_pad_.load() && pad_draw_snapshot.pad_present;
            if (!last_pad_test_label_.empty() && last_pad_test_ms_ > 0) {
                const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count();
                p.last_button = last_pad_test_label_;
                p.last_button_age_s = std::max(0.0, static_cast<double>(now_ms - last_pad_test_ms_) / 1000.0);
            }
            std::vector<std::string> pad_connected;
            for (int i = 0; i < 4; i++)
                if ((pad_draw_snapshot.pads_mask & (1u << i)) &&
                    !pad_draw_snapshot.pad_names[static_cast<size_t>(i)].empty())
                    pad_connected.push_back(pad_draw_snapshot.pad_names[static_cast<size_t>(i)]);
            std::vector<std::string> bt_connected;
            for (const auto &d : p.paired)
                if (d.connected) bt_connected.push_back(d.name);
            p.connected = application::merge_connected_controllers(pad_connected, bt_connected);
            lock.unlock();
            screens::pairing(ui_, p, pip_active);
            break;
        }
        case Screen::Error: {
            std::string title = err_title_, msg = err_msg_, ok_label = err_ok_label_, alt_label = err_alt_label_;
            const int focus = err_focus_;
            bool show_log = err_show_log_;
            lock.unlock();
            screens::error(ui_, title, msg, show_log ? ports::log_tail(8) : std::vector<std::string>{},
                           ok_label.c_str(), alt_label.empty() ? nullptr : alt_label.c_str(), focus);
            break;
        }
        case Screen::Streaming:
            break;
    }
    bool draw_preflight = false;
    int preflight_focus = 0;
    bool preflight_hint_pad = false;
    if (lock.owns_lock()) {
        draw_preflight = preflight_state_.open;
        preflight_focus = preflight_state_.focus;
        preflight_hint_pad = shell_.hint_pad;
        lock.unlock();
    } else {
        std::lock_guard<std::mutex> relock(m_);
        draw_preflight = preflight_state_.open;
        preflight_focus = preflight_state_.focus;
        preflight_hint_pad = shell_.hint_pad;
    }
    if (draw_preflight &&
        (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
         screen == Screen::GameDetail)) {
        ui_.set_hover_enabled(true);
        screens::controller_preflight_modal(ui_, preflight_focus, preflight_hint_pad);
    }
    if (pip_active && !pip_modal && !draw_preflight &&
        (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
         screen == Screen::GameDetail || screen == Screen::Settings || screen == Screen::Pair))
        screens::pip_overlay(ui_, pip_title, pip_live, pip_paused);
    if (screen != Screen::BootIntro && !toast_messages.empty()) screens::toast_overlay(ui_, toast_messages, pip_active);
    if (screen != Screen::BootIntro) screens::preview_watermark(ui_);
    capture_pending_ui_screenshot(screen);
    SDL_RenderPresent(ui_.renderer());
}

}  // namespace xs::tv::app_detail
