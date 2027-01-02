#include "tv_app.hpp"
#include "app_clock_internal.hpp"
#include "application/frame_policy.hpp"

namespace xs::tv::app_detail {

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
          sink_(sink), supports_1440p_(sink_.supports_video_resolution(2560, 1440)),
          update_port_(update_port), social_(social), companion_(companion),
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
    ui_thread_id_ = std::this_thread::get_id();
    {
        const auto caps = platform_.capabilities();
        const bool initial_touch = ui::initial_touch_input_mode(caps);
        touch_input_mode_.store(initial_touch, std::memory_order_release);
        ui_.set_form_factor(caps.form_factor);
        ui_.set_touch_mode(initial_touch);
    }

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
    settings_.resolution =
        settings_.effective_resolution(platform_.capabilities().modern_decoder, supports_1440p_);
    if (platform_.capabilities().supports_display_mode) {
        if (settings_.display_mode == 1 && !window_.is_fullscreen()) {
            (void)window_.set_fullscreen(true);
        }
        sync_display_mode_from_window_locked();
    }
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
    sink_.set_video_upscaling(settings_.effective_video_upscaling(),
                              settings_.effective_video_sharpness_pct());
    last_refresh_ms_ = clock_.monotonic_ms();
    sync_controller_settings();
    sync_motion_tier_locked();
    sync_accessibility_locked();
    (void)sync_ui_scale_viewport_locked();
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

void App::mark_video_frame_ready() {
    video_frame_dirty_.store(true, std::memory_order_release);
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

void App::set_streaming_change_callback(std::function<void(bool)> cb) {
    streaming_change_cb_ = std::move(cb);
}

void App::set_event_filter_hook(std::function<bool(const SDL_Event &)> hook) {
    event_filter_hook_ = std::move(hook);
}

void App::request_stream_overlay_redraw() {
    stream_overlay_dirty_.store(true, std::memory_order_release);
    mark_stream_dirty();
    wake_ui();
}

void App::clamp_portable_scroll_offsets_locked() {
    scroll_momentum_.cancel();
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

bool App::sync_ui_scale_viewport_locked() {
    const ports::FormFactor ff = ui_.form_factor();
    int out_w = ui_.output_width();
    int out_h = ui_.output_height();
    if (ui_.renderer()) {
        int rw = 0, rh = 0;
        SDL_GetRendererOutputSize(ui_.renderer(), &rw, &rh);
        if (rw > 0 && rh > 0) {
            out_w = rw;
            out_h = rh;
        }
    }
    const ui::LogicalViewport base_vp = ui::compute_logical_viewport(ff, out_w, out_h, 100);
    const ui::LogicalViewport scaled_vp =
        ui::compute_logical_viewport(ff, out_w, out_h, settings_.effective_ui_scale_pct());
    const bool changed =
        ui_.set_logical_viewport(scaled_vp.width, scaled_vp.height, base_vp.width, base_vp.height);
    if (changed) {
        art_hash_valid_ = false;
        art_req_dirty_.store(true, std::memory_order_release);
    }
    return changed;
}

void App::on_viewport_changed() {
    ui_.refresh_render_state();
    ui::ViewportVideoResyncMode resync_mode = ui::ViewportVideoResyncMode::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        sync_display_mode_from_window_locked();
        if (screen_ == Screen::Settings) refresh_settings_rows();
        const bool viewport_changed = sync_ui_scale_viewport_locked();
        art_hash_valid_ = false;
        art_req_dirty_.store(true, std::memory_order_release);
        clamp_portable_scroll_offsets_locked();
        resync_mode = ui::resolve_viewport_video_resync(ui_.form_factor(), stream_ != nullptr,
                                                        session_overlay_, pip_live_, pip_paused_,
                                                        viewport_changed);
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
        (void)sync_ui_scale_viewport_locked();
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
    if (s != screen_) {
        close_diagnostics_dialog_locked();
        if (shell_.confirm == screens::kConfirmQuit) {
            shell_.confirm = screens::kConfirmNone;
            shell_.dialog_focus = 1;
        }
    }
    screen_ = s;
}

void App::request_quit_confirm() {
    std::lock_guard<std::mutex> lock(m_);
    request_quit_confirm_locked();
}

void App::request_quit_confirm_locked() {
    close_diagnostics_dialog_locked();
    shell_.confirm = screens::kConfirmQuit;
    shell_.confirm_session = session_overlay_ && stream_ != nullptr;
    shell_.dialog_focus = 1;  // safe default: Cancel
    mark_ui_dirty();
}

bool App::handle_quit_confirm_key_locked(UiAction k) {
    if (shell_.confirm != screens::kConfirmQuit) return false;
    if (k == UiAction::Back || k == UiAction::Exit) {
        shell_.confirm = screens::kConfirmNone;
        shell_.dialog_focus = 1;
    } else if (k == UiAction::Confirm) {
        const bool do_quit = (shell_.dialog_focus == 0);
        shell_.confirm = screens::kConfirmNone;
        shell_.dialog_focus = 1;
        if (do_quit) quit_ = true;
    } else {
        shell_.dialog_focus = application::step_two_button_dialog_focus(shell_.dialog_focus, k, true);
    }
    mark_ui_dirty();
    return true;
}

bool App::handle_quit_confirm_pointer_locked(int hit_id) {
    if (shell_.confirm != screens::kConfirmQuit) return false;
    if (hit_id == screens::hit::kDialogConfirm) {
        shell_.confirm = screens::kConfirmNone;
        shell_.dialog_focus = 1;
        quit_ = true;
    } else if (hit_id == screens::hit::kDialogCancel) {
        shell_.confirm = screens::kConfirmNone;
        shell_.dialog_focus = 1;
    }
    mark_ui_dirty();
    return true;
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
    const bool cast_waiting_view =
        (cast_modal_.view == screens::CastModalView::WaitingApproval);
    if (cast_modal_.open &&
        (cast_modal_.scanning ||
         (cast_waiting_view ? (cast_modal_.busy && cast_modal_.error.empty()) : cast_modal_.busy)))
        return true;
    if (google_cast_modal_.open && (google_cast_modal_.scanning || google_cast_modal_.connecting))
        return true;
    if (s == Screen::BootIntro) return boot_intro_.active;
    if (scroll_momentum_.needs_tick() && s == scroll_momentum_screen_ && !modal_owns_input_locked()) {
        return true;
    }
    if (motion_.active(t)) return true;

    ui::LoadingAnimationWakeInputs loading_wake;
    loading_wake.tier = motion_.tier;
    loading_wake.home_loading = (s == Screen::Home) && startup_refreshing_ &&
                                home_.titles.empty() && home_.consoles.empty();
    loading_wake.library_loading = (s == Screen::Library) && startup_refreshing_ &&
                                   all_titles_.empty();
    loading_wake.consoles_loading = (s == Screen::Consoles) && startup_refreshing_ &&
                                    consoles_.empty();
    loading_wake.detail_loading = (s == Screen::GameDetail) && !detail_.tile.meta_loaded &&
                                  detail_.tile.name.empty() && detail_.tile.description.empty() &&
                                  !detail_.tile.product_id.empty() &&
                                  art_.is_meta_pending(detail_.tile.product_id);
    loading_wake.guide_open = (shell_.overlay == screens::Overlay::Guide);
    loading_wake.guide_achievements_loading =
        (shell_.guide_tab == screens::guide_tab::kAchievements) &&
        shell_.social.achievements_loading && shell_.social.achievements.empty();
    loading_wake.guide_friends_loading =
        (shell_.guide_tab == screens::guide_tab::kFriends) &&
        shell_.social.friends_loading && shell_.social.friends.empty();
    loading_wake.cast_modal_open = cast_modal_.open;
    loading_wake.cast_waiting_approval = cast_waiting_view;
    loading_wake.cast_waiting_busy = cast_modal_.busy;
    loading_wake.cast_waiting_has_error = !cast_modal_.error.empty();
    if (ui::should_animate_loading_shell(loading_wake)) return true;

    switch (s) {
        case Screen::SignIn:
            // Spinner while requesting/confirming the code; a code + error is fully static.
            return signin_.error.empty() || signin_.code.empty();
        case Screen::Busy:
            return motion_.tier != ui::MotionTier::Minimal;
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
        on_error_ok_ = [this] { load_home(); };
        const auto err_mode =
            account_switch_.resolve_load_home_error_mode(roster_, sign_in_.has_session());
        if (err_mode == AccountSwitchErrorMode::RestorePreviousAccount) {
            err_alt_label_ = "Back";
            on_error_alt_ = [this] { finish_account_switch_cancel(); };
            on_error_back_ = [this] { finish_account_switch_cancel(); };
        } else if (err_mode == AccountSwitchErrorMode::SignOutOrQuit) {
            err_alt_label_ = "Sign out";
            on_error_alt_ = [this] { sign_out(); };
            on_error_back_ = [this] { request_quit_confirm(); };
        } else {
            err_alt_label_.clear();
            on_error_alt_ = nullptr;
            on_error_back_ = [this] { request_quit_confirm(); };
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
}

// Dev-bridge panic/stop: drop virtual input, cancel a busy job, or end a live session safely.
void App::panic() {
    release_pad();
    if (current() == Screen::Busy) {
        std::lock_guard<std::mutex> lock(m_);
        cancel_auto_reconnect_locked();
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

}  // namespace xs::tv::app_detail
