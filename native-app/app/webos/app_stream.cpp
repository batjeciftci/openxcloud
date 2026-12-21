#include "app/webos/app_webos.hpp"

namespace xs::webos::app_detail {

void App::set_ndl_display_rect(const screens::PipRect &r) {
    int sx = ui_.width() > 0 ? r.x * 1920 / ui_.width() : r.x;
    int sy = ui_.height() > 0 ? r.y * 1080 / ui_.height() : r.y;
    int sw = ui_.width() > 0 ? r.w * 1920 / ui_.width() : r.w;
    int sh = ui_.height() > 0 ? r.h * 1080 / ui_.height() : r.h;
    sink_.set_display_area(sx, sy, sw, sh);
}

void App::set_ndl_fullscreen() { sink_.set_display_area(0, 0, 1920, 1080); }

void App::enter_pip_browse() {
    std::unique_lock<std::mutex> lock(m_);
    if (!stream_ || !stream_->running()) return;
    release_pad_locked();
    menu_open_ = false;
    stream_confirm_ = 0;
    session_overlay_ = true;
    pip_live_ = true;
    pip_paused_ = false;
    home_.focus = home_.titles.empty() ? (home_.consoles.empty() && home_.featured.empty() ? -2 : -4) : 1;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.header_focused = true;
    shell_.header_cursor = screens::shell_focus::kHome;
    screen_ = Screen::Home;
    normalize_shell_focus_locked();
    refresh_input_live_locked();
    session_use_case_.set_picture_in_picture(true);
    session_use_case_.set_background(false);
    screens::PipRect r = screens::pip_rect(ui_);
    lock.unlock();
    set_ndl_display_rect(r);
    wake_ui();
    LOGI("main", "Session moved to PiP %dx%d at %d,%d; browsing UI", r.w, r.h, r.x, r.y);
}

void App::resume_session() {
    bool ok = false;
    bool paused = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (stream_ && stream_->running()) {
            paused = pip_paused_;
            set_ndl_fullscreen();
            screen_ = Screen::Streaming;
            menu_open_ = false;
            stream_confirm_ = 0;
            session_overlay_ = false;
            pip_live_ = false;
            pip_paused_ = false;
            drew_transparent_ = false;
            drew_hud_ = false;
            drew_stream_hint_ = false;
            drew_stall_hint_ = false;
            stream_started_ = {};
            drawn_hud_lines_.clear();
            hud_lines_.clear();
            last_hud_ = {};
            last_stats_ = std::chrono::steady_clock::now();
            // Arm the sink before resuming the stream so the resume keyframe request is ready.
            if (paused) sink_.set_background(false);
            session_use_case_.set_picture_in_picture(false);
            session_use_case_.set_background(false);
            refresh_input_live_locked();
            ok = true;
        }
    }
    if (!ok) {
        stop_stream();
        show_error("The stream ended", "The session ended while you were in the menu.", "Back");
        on_error_ok_ = [this] { set_screen(Screen::Home); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    } else {
        LOGI("main", "Resumed background session");
    }
    wake_ui();
}

// Same-target requests resume the live session without a Busy screen, worker or new backend
// session. A dead handle is torn down so the caller can start a fresh session instead.
bool App::try_resume_target(const application::SessionTarget &requested) {
    const std::optional<application::SessionTarget> active =
        session_use_case_.active() ? session_use_case_.target() : std::nullopt;
    if (application::resolve_session_intent(active, requested) !=
        application::SessionAction::ResumeExisting)
        return false;
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        running = stream_ && stream_->running();
    }
    if (!running) {
        LOGI("main", "Active %s session handle ended; starting a fresh session",
             requested.source == PlaySource::Console ? "Remote Play" : "cloud");
        stop_stream();
        return false;
    }
    if (current() == Screen::Streaming) {
        LOGI("main", "Already streaming the requested %s session; ignoring duplicate start",
             requested.source == PlaySource::Console ? "Remote Play" : "cloud");
        return true;
    }
    LOGI("main", "Resuming existing %s session", requested.source == PlaySource::Console ? "Remote Play" : "cloud");
    resume_session();
    return true;
}

void App::connect_cloud(const Game &t) {
    if (t.id.empty()) return;
    if (try_resume_target({PlaySource::Cloud, t.id})) return;
    if (!t.cloud_playable) {
        const Screen back = current();
        show_error("Can't play on Cloud", "This title isn't available to stream on Xbox Cloud Gaming.", "Back");
        on_error_ok_ = [this, back] { set_screen(back); };
        on_error_back_ = [this, back] { set_screen(back); };
        return;
    }
    if (session_use_case_.active())
        LOGI("main", "Stopping active session before starting requested cloud session");
    set_failure_title("Couldn\xE2\x80\x99t start cloud session");
    run([this, t] { job_connect_cloud(t); }, std::string(i18n::tr("Starting")) + " " + game_label(t));
    on_error_ok_ = [this, t] { connect_cloud(t); };
    on_error_back_ = [this] { set_screen(Screen::Home); };
}

void App::connect_console(const Console &c) {
    if (c.id.empty()) return;
    if (try_resume_target({PlaySource::Console, c.id})) return;
    if (session_use_case_.active())
        LOGI("main", "Stopping active session before starting requested Remote Play session");
    set_failure_title("Couldn\xE2\x80\x99t start Remote Play");
    run([this, c] { job_connect_console(c); }, std::string(i18n::tr("Connecting to")) + " " + console_label(c),
        true, true);
    on_error_ok_ = [this, c] { connect_console(c); };
    on_error_back_ = [this] { set_screen(Screen::Home); };
}

void App::restart_console(ConsoleId console_id) {
    menu_open_ = false;
    stream_confirm_ = 0;
    stream_dialog_focus_ = 1;
    stop_stream();
    set_failure_title("Couldn\xE2\x80\x99t restart Xbox");
    on_error_ok_ = [this] {
        set_screen(Screen::Home);
        request_refresh();
    };
    on_error_back_ = [this] {
        set_screen(Screen::Home);
        request_refresh();
    };
    run([this, console_id = std::move(console_id)] { job_restart_console(console_id); }, "Restarting Xbox",
        false);
    last_stats_ = std::chrono::steady_clock::now();
}

void App::sign_out() {
    LOGI("main", "Signing out");
    finish_worker();
    stop_stream();
    sign_in_.sign_out();
    {
        std::lock_guard<std::mutex> lock(m_);
        home_ = {};
        library_ = {};
        consoles_view_ = {};
        shell_ = {};
        recent_titles_.clear();
        library_titles_.clear();
        all_titles_.clear();
        consoles_.clear();
        settings_focus_ = 0;
        settings_category_ = 0;
        settings_category_focus_ = false;
        settings_confirm_action_ = 0;
        close_update_dialog_locked();
        pair_return_screen_ = Screen::Home;
        for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
        art_tex_.clear();
        art_order_.clear();
        art_visible_hash_ = 0;
        art_hash_valid_ = false;
        avatar_bytes_.clear();
        avatar_dirty_ = true;
    }
    art_.clear_images();
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_decode_in_.clear();
        art_decode_out_.clear();
    }
    load_home();
}

std::string App::effective_locale() const {
    int index = std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1);
    std::string l = Settings::kLocales[index];
    if (index == 0 || l == "System") return system_locale();
    return l;
}

StreamOptions App::make_stream_options(bool console) {
    const bool wants_1440 = settings_.resolution == 4 && g_modern_tv;
    bool supports_1440 = true;
    if (wants_1440) {
        supports_1440 = sink_.supports_video_resolution(2560, 1440);
        if (!supports_1440)
            LOGW("main", "Video decoder capabilities do not support 2560x1440; falling back to 1080p profile");
    } else if (settings_.resolution == 4 && !g_modern_tv) {
        LOGW("main", "webOS 4 cannot request 1440p; falling back to existing %s profile",
             console ? "720p" : "1080p");
    }
    const application::StreamProfile profile =
        application::stream_profile_for(g_modern_tv, console, settings_.resolution, supports_1440);
    StreamOptions opts;
    // Existing Auto/720p/1080p/1080p HQ profiles stay unchanged. 1440p uses the modern web
    // identity (CloudNow xbox-web-www-29.19.17-sdk-10.6.57) with 2560x1440 reported size.
    opts.os_name = profile.os_name;
    opts.width = profile.width;
    opts.height = profile.height;
    opts.modern_web_profile = profile.modern_web;
    opts.resolution_alias = profile.resolution_alias;
    opts.on_resolution_changed = [this](int width, int height) {
        stream_width_.store(width);
        stream_height_.store(height);
        sink_.set_video_info(width, height, settings_.effective_fps(g_modern_tv));
    };
    opts.max_fps = settings_.effective_fps(g_modern_tv);
    opts.max_kbps = Settings::kBitrates[settings_.bitrate];
    opts.locale = effective_locale();
    opts.tz_offset_minutes = tz_offset_minutes();
    opts.h264_profile = std::clamp(settings_.codec_profile, 0, 2);
    opts.prefer_ipv6 = settings_.prefer_ipv6 != 0;
    opts.allow_modern_input = application::modern_input_allowed(settings_.local_coop != 0);
    opts.link_hint = detect_link_hint();
    opts.region = console ? auth_.selected_console_region() : auth_.selected_cloud_region();
    opts.backend = sink_.video_backend();
    opts.receive_buffer_kib = static_cast<uint32_t>(std::max(0, receive_buffer_kib()));
    opts.on_status = [this](const std::string &text) {
        std::lock_guard<std::mutex> lock(m_);
        busy_detail_ = text;
    };
    return opts;
}

// Worker: sign in (if needed), then profile + consoles -> Home.
void App::job_home() {
    set_failure_title("Couldn\xE2\x80\x99t sign in");
    PlayerProfile p;
    bool have_profile = false;
    if (!sign_in_.has_session()) {
        {
            std::lock_guard<std::mutex> lock(m_);
            signin_ = {};
            screen_ = Screen::SignIn;
        }
        wake_ui();
        while (!sign_in_.has_session()) {
            auto signed_in = sign_in_.sign_in(
                [this](const SignInRequest &request) {
                    LOGI("auth", "Sign-in code shown (expires in %d s)", request.expires_in_seconds);
                    if (diagnostics_ && !request.code.empty())
                        diagnostics_->add_private_terms({request.code});
                    std::lock_guard<std::mutex> lock(m_);
                    signin_.uri = request.uri;
                    signin_.code = request.code;
                    code_deadline_ =
                        std::chrono::steady_clock::now() + std::chrono::seconds(request.expires_in_seconds);
                },
                [this] { return cancel_.load(); });
            if (signed_in) {
                p = *signed_in;
                have_profile = true;
                break;
            }
            if (signed_in.error().code == "expired") {
                LOGI("auth", "Code expired; getting a new one");
                std::lock_guard<std::mutex> lock(m_);
                signin_.code.clear();
                continue;
            }
            if (signed_in.error().code == "cancelled") throw Stream::Cancelled();
            if (signed_in.error().code == "rejected") {
                rejected_ = true;
                return;
            }
            throw std::runtime_error("Sign-in failed. Check the code and your connection, then try again.");
        }
        set_busy("Loading your profile", "");
    }
    if (!have_profile) {
        set_failure_title("Couldn\xE2\x80\x99t load your profile");
        auto restored = sign_in_.restore();
        if (!restored) {
            if (restored.error().code == "rejected") {
                rejected_ = true;
                return;
            }
            throw std::runtime_error("Couldn\xE2\x80\x99t load your profile. Check your connection and try again.");
        }
        p = *restored;
    }
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    application::apply_preview_identity(p);
#endif
    std::string pic;
    if (!p.picture_url.empty()) {
        ports::HttpRequest request;
        request.method = "GET";
        request.url = p.picture_url + (p.picture_url.find('?') == std::string::npos ? "?" : "&") +
                      "w=208&h=208&format=png";
        request.headers["Accept"] = "image/*";
        auto r = http_.send(request);
        if (r && r->ok()) pic = r->body;
        else LOGW("main", "Gamerpic download failed (%ld)", r ? r->status : 0);
    }
    set_failure_title("Couldn\xE2\x80\x99t load cloud games");
    set_busy("Loading your profile", "Fetching consoles and cloud games");
    std::vector<Console> consoles;
    std::vector<Game> titles;
    std::string catalog_error;
    std::thread con_thread([this, &consoles] {
        try {
            auto result = catalog_.consoles();
            if (result) consoles = *result;
            else LOGW("main", "Remote Play consoles unavailable: %s", result.error().message_key.c_str());
        } catch (const std::exception &e) {
            LOGW("main", "Remote Play consoles unavailable: %s", e.what());
        }
    });
    try {
        auto loaded = catalog_.load_with_recent(CatalogOffering::GamePass, 25);
        if (loaded) titles = *loaded;
        else catalog_error = loaded.error().message_key;
    } catch (const std::exception &e) {
        catalog_error = e.what();
    }
    con_thread.join();
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    application::apply_preview_identity(consoles);
#endif
    size_t recent_count = 0;
    for (const auto &t : titles) if (t.recent) recent_count++;
    if (catalog_error.empty() && !titles.empty()) {
        // Prefetch Store display metadata for the first visible Home/Library tiles so the first
        // paint already shows real game titles (not opaque IDs).
        std::vector<std::string> ids;
        auto push_pid = [&](const std::string &pid) {
            if (pid.empty() || ids.size() >= 18) return;
            if (std::find(ids.begin(), ids.end(), pid) == ids.end()) ids.push_back(pid);
        };
        std::vector<const Game *> recent;
        for (const auto &t : titles)
            if (t.recent) recent.push_back(&t);
        std::sort(recent.begin(), recent.end(),
                  [](const Game *a, const Game *b) { return a->recent_rank < b->recent_rank; });
        for (size_t i = 0; i < recent.size() && i < static_cast<size_t>(screens::kJumpPerPage); i++)
            push_pid(recent[i]->product_id);
        size_t library_prefetch = 0;
        for (const auto &t : titles) {
            if (library_prefetch >= 10) break;
            push_pid(t.product_id);
            library_prefetch++;
        }
        auto pre = art_.prefetch_meta(ids);
        if (!pre.empty()) {
            std::unordered_map<std::string, std::string> names;
            for (const auto &u : pre)
                if (!u.meta.name.empty()) names[u.product_id] = u.meta.name;
            for (auto &t : titles) {
                auto it = names.find(t.product_id);
                if (it != names.end()) {
                    t.name = it->second;
                    t.meta_loaded = true;
                }
            }
        }
    }
    for (const auto &c : consoles)
        LOGD("main", "Console: %s (%s) status %d", c.name.c_str(), c.type.c_str(), static_cast<int>(c.status));
    if (!catalog_error.empty()) throw std::runtime_error(catalog_error);
    for (size_t i = 0; i < titles.size() && i < 8; i++)
        LOGD("main", "Title: %s (%s)", titles[i].name.c_str(), titles[i].id.c_str());
    LOGI("main", "Cloud catalog: %zu titles, %zu recent, %zu consoles", titles.size(), recent_count,
         consoles.size());
#if !defined(XC_PREVIEW_BUILD) || !XC_PREVIEW_BUILD
    if (diagnostics_)
        diagnostics_->add_private_terms({p.gamertag, p.display_name, p.real_name});
#endif
    std::lock_guard<std::mutex> lock(m_);
    if (cancel_) throw Stream::Cancelled();
    shell_ = [&] {
        screens::Shell sh;
        sh.gamertag = p.gamertag;
        sh.display_name = p.display_name;
        sh.real_name = p.real_name;
        return sh;
    }();
    shell_.header_cursor = screens::shell_focus::kHome;
    home_ = {};
    library_ = {};
    consoles_view_ = {};
    home_.saved_jump_focus = 1;
    home_.lower_focus = 0;
    library_.filters = catalog_filter::kAll;
    library_.filter_cursor = 0;
    library_.query.clear();
    library_.keyboard_open = false;
    library_.key_focus = 0;
    library_.saved_focus = 1;
    library_.scroll_row = 0;
    set_titles(titles);
    set_consoles(consoles);
    if (home_.titles.empty())
        home_.focus = (!home_.consoles.empty() || !home_.featured.empty()) ? -4 : -2;
    else
        home_.focus = 1;
    library_.focus = library_titles_.empty() ? screens::kLibraryFocusFilters : 1;
    consoles_view_.focus = 0;
    consoles_view_.saved_focus = 0;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.dialog_focus = 1;
    settings_focus_ = 0;
    settings_category_ = 0;
    settings_category_focus_ = false;
    refresh_settings_rows();
    sync_settings_selection_locked();
    last_refresh_ms_ = clock_.monotonic_ms();
    avatar_bytes_ = pic;
    avatar_dirty_ = true;
    screen_ = Screen::Home;
    normalize_shell_focus_locked();
}

// Worker-side cleanup after a start that succeeded but cannot be published (cancel/error).
void App::abort_started_session() {
    session_use_case_.stop();
    sink_.close();
}

// Worker: publish a freshly started session to the app state, or tear it down on cancel.
void App::finish_stream_start(bool cloud, const ConsoleId &console_id, const std::string &desc) {
    if (!stream_adapter_.stream()) {
        abort_started_session();
        throw std::runtime_error("The stream ended before it started.");
    }
    last_stats_ = std::chrono::steady_clock::now();
    stream_started_ = std::chrono::steady_clock::now();
    drew_stream_hint_ = false;
    drew_stall_hint_ = false;
    stall_hint_pending_ = false;
    stall_hint_shown_ = false;
    stall_hint_until_ = {};
    hud_lines_.clear();
    drawn_hud_lines_.clear();
    drawn_toast_lines_.clear();
    last_hud_ = {};
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        cancelled = cancel_.load();
        if (!cancelled) {
            stream_kind_cloud_ = cloud;
            stream_console_id_ = cloud ? ConsoleId{} : console_id;
            stream_desc_ = desc;
            session_overlay_ = false;
            pip_live_ = false;
            pip_paused_ = false;
            stream_modern_input_ = stream_ != nullptr && stream_->modern_input();
            stream_local_coop_ = settings_.local_coop != 0;
            input_router_.set_stream_aggregate_pads(stream_modern_input_);
            active_coop_notice_ = application::InputCoopNotice::None;
            toasts_.dismiss("coop_share");
            toasts_.dismiss("coop_forced_v2");
            toasts_.dismiss("coop_restart");
            const uint8_t pad_mask = input_router_.pads_mask();
            const bool effective_coop = application::effective_local_coop(stream_modern_input_);
            const char *fallback_reason =
                application::input_coop_fallback_reason(stream_local_coop_, stream_modern_input_);
            LOGI("input",
                 "Stream input route: %s; aggregation=%s; physical_pads=%d (0x%02x); local_coop_setting=%s; "
                 "requested_local_coop=%s; effective_local_coop=%s; fallback_reason=%s",
                 stream_modern_input_ ? "V2" : "legacy",
                 stream_modern_input_ ? "all controllers -> wire slot 0 (shared Player 1)" : "per-controller wire slots",
                 application::present_pad_count(pad_mask), static_cast<unsigned>(pad_mask),
                 settings_.local_coop ? "on" : "off", stream_local_coop_ ? "on" : "off",
                 effective_coop ? "on" : "off", fallback_reason);
            if (application::local_coop_forced_v2_shared(stream_local_coop_, stream_modern_input_)) {
                LOGW("input",
                     "Local co-op requested but service offered no legacy input; forced to V2 shared wire slot 0 "
                     "(effective_local_coop=off, fallback_reason=%s)",
                     fallback_reason);
            }
            screen_ = Screen::Streaming;
            refresh_input_live_locked();
        }
    }
    wake_ui();
    if (cancelled) {
        abort_started_session();
        throw Stream::Cancelled();
    }
}

// Worker: start a cloud session for title `t` -> Streaming.
void App::job_connect_cloud(const Game &t) {
    StreamOptions opts = make_stream_options(false);
    LOGI("main", "Cloud session locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
         opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
         settings_.resolution_label(g_modern_tv).c_str());
    stream_width_.store(opts.width);
    stream_height_.store(opts.height);
    sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
    sink_.set_video_info(opts.width, opts.height, opts.max_fps);
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_detail_ = "Starting cloud session";
        if (cancel_) throw Stream::Cancelled();
    }
    auto wait = catalog_.wait_text(t.id);
    if (wait && !wait->empty()) {
        std::lock_guard<std::mutex> lock(m_);
        busy_detail_ = *wait;
    }
    stream_adapter_.set_options(opts);
    ports::TransportConfig config;
    config.prefer_ipv6 = opts.prefer_ipv6;
    config.max_kbps = opts.max_kbps;
    auto started = session_use_case_.start_cloud(t.id, config);
    if (!started) {
        abort_started_session();
        if (started.error().code == "cancelled") throw Stream::Cancelled();
        throw std::runtime_error(started.error().message_key);
    }
    finish_stream_start(true, ConsoleId{}, game_label(t));
}

// Worker: ask Xbox SmartGlass to restart the linked console after the stream stopped.
void App::job_restart_console(const ConsoleId &console_id) {
    auto result = console_control_.restart_console(console_id);
    if (result) {
        show_error("Restarting Xbox",
                   "Your console is restarting. It will be back online in about a minute.", "OK");
        return;
    }
    show_error("Couldn\xE2\x80\x99t restart Xbox", result.error().message_key, "OK");
}

// Worker: start a Remote Play session on console `c` -> Streaming.
void App::job_connect_console(const Console &c) {
    StreamOptions opts = make_stream_options(true);
    LOGI("main", "Remote Play locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
         opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
         settings_.resolution_label(g_modern_tv).c_str());
    stream_width_.store(opts.width);
    stream_height_.store(opts.height);
    sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
    sink_.set_video_info(opts.width, opts.height, opts.max_fps);
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_detail_ = "Starting Remote Play";
        if (cancel_) throw Stream::Cancelled();
    }
    stream_adapter_.set_options(opts);
    ports::TransportConfig config;
    config.prefer_ipv6 = opts.prefer_ipv6;
    config.max_kbps = opts.max_kbps;
    auto started = session_use_case_.start_console(c.id, config);
    if (!started) {
        abort_started_session();
        if (started.error().code == "cancelled") throw Stream::Cancelled();
        throw std::runtime_error(started.error().message_key);
    }
    finish_stream_start(false, c.id, console_label(c));
}

void App::watch_stream() {
    if (!stream_->running()) {
        auto why = stream_->end_reason();
        std::string detail = describe_console_disconnect(stream_->end_detail());  // before stop_stream() frees it
        LOGI("main", "Stream ended (%d)", static_cast<int>(why));
        bool cloud = stream_kind_cloud_;
        stop_stream();
        std::string text = why == Stream::EndReason::ConsoleDisconnected
                               ? (cloud ? "Your cloud session ended." : "Your Xbox ended the stream.")
                               : (cloud ? "The connection to your cloud session was lost."
                                        : "The connection to your Xbox was lost.");
        if (!detail.empty()) text += "\n\n" + std::string(i18n::tr("Reason given")) + ": " + detail;
        show_error("The stream ended", text, "Reconnect");
        return;
    }
    if (!pip_paused_ && sink_.take_keyframe_request()) stream_->request_keyframe();
    if (sink_.failed()) {
        stop_stream();
        show_error("Couldn\xE2\x80\x99t start the video", "The TV\xE2\x80\x99s video decoder failed to open.");
        return;
    }
    if (!stall_hint_pending_ && !stall_hint_shown_ && stream_adapter_.network_trouble())
        stall_hint_pending_ = true;
    if (ports::log_debug_enabled() && std::chrono::steady_clock::now() - last_stats_ > std::chrono::seconds(5)) {
        log_stats(stream_adapter_, sink_);
        last_stats_ = std::chrono::steady_clock::now();
    }
}

// V2 sessions aggregate every active physical controller into wire slot 0. Normal 2+ pad play
// with Local co-op off shows the shared-Player-1 notice; a Local co-op request forced onto a
// V2-only service shows a distinct legacy-unavailable notice once per session episode.
void App::check_coop_notice() {
    std::lock_guard<std::mutex> lock(m_);
    const uint8_t pads_mask = input_router_.pads_mask();
    const application::InputCoopNotice notice = application::input_coop_notice(
        stream_ != nullptr, stream_local_coop_, stream_modern_input_, pads_mask);
    if (notice == active_coop_notice_) return;
    if (active_coop_notice_ == application::InputCoopNotice::SharedPlayerOne) toasts_.dismiss("coop_share");
    if (active_coop_notice_ == application::InputCoopNotice::LocalCoopUnavailableV2)
        toasts_.dismiss("coop_forced_v2");
    active_coop_notice_ = notice;
    if (notice == application::InputCoopNotice::SharedPlayerOne) {
        LOGW("input",
             "V2 single-player aggregation: %d physical controllers share wire slot 0 (requested_local_coop=off, "
             "effective_local_coop=off, fallback_reason=%s); enable Local co-op and restart for separate players",
             application::present_pad_count(pads_mask),
             application::input_coop_fallback_reason(false, true));
        toasts_.push("coop_share",
                     i18n::tr("Controllers share Player 1 because Local co-op is off. Turn on Local co-op in "
                              "Settings and restart the session for separate players."),
                     clock_.monotonic_ms(), 10000);
    } else if (notice == application::InputCoopNotice::LocalCoopUnavailableV2) {
        LOGW("input",
             "Local co-op requested but service offered no legacy input; controllers share wire slot 0 "
             "(requested_local_coop=on, effective_local_coop=off, fallback_reason=%s, physical_pads=%d)",
             application::input_coop_fallback_reason(true, true), application::present_pad_count(pads_mask));
        toasts_.push("coop_forced_v2",
                     i18n::tr("Local co-op is unavailable because this service only offers V2 input. Controllers "
                              "share Player 1 for this session; restart when legacy input is available."),
                     clock_.monotonic_ms(), 10000);
    }
    mark_ui_dirty();
}

void App::maybe_controller_menu() {
    const uint8_t guide_mask = input_router_.guide_held_mask();
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_);
    bool trigger = false;
    for (int i = 0; i < 4; i++) {
        const bool held = (guide_mask & (1u << i)) != 0;
        if (!held) {
            nexus_since_[i] = {};
            nexus_triggered_[i] = false;
            continue;
        }
        if (nexus_since_[i].time_since_epoch().count() == 0) {
            nexus_since_[i] = now;
            continue;
        }
        if (!nexus_triggered_[i] && now - nexus_since_[i] > std::chrono::milliseconds(650)) {
            nexus_triggered_[i] = true;
            trigger = true;
        }
    }
    if (trigger) {
        release_pad_locked();
        menu_open_ = true;
        menu_focus_ = 0;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        refresh_input_live_locked();
        mark_ui_dirty();
        LOGI("input", "Controller Guide long-press: opening native stream menu");
    }
}

void App::update_hud() {
    if (!stream_) return;
    auto now = std::chrono::steady_clock::now();
    if (last_hud_.time_since_epoch().count() == 0) {
        auto initial = stream_adapter_.stats_snapshot();
        last_hud_ = now;
        hud_prev_frames_ = initial.video_frames;
        hud_prev_bytes_ = initial.video_bytes;
        return;
    }
    double dt = std::chrono::duration<double>(now - last_hud_).count();
    auto s = stream_adapter_.stats_snapshot();
    uint64_t frames = s.video_frames, bytes = s.video_bytes;
    double fps = dt > 0.05 ? (frames - hud_prev_frames_) / dt : 0;
    double mbps = dt > 0.05 ? (bytes - hud_prev_bytes_) * 8.0 / dt / 1e6 : 0;
    last_hud_ = now;
    hud_prev_frames_ = frames;
    hud_prev_bytes_ = bytes;
    const int requested_w = s.requested_width ? static_cast<int>(s.requested_width) : stream_width_.load();
    const int requested_h = s.requested_height ? static_cast<int>(s.requested_height) : stream_height_.load();
    const bool have_delivered = s.delivered_resolution_valid;
    const uint32_t delivered_w = s.delivered_width;
    const uint32_t delivered_h = s.delivered_height;
    application::HudInputs in;
    in.stats = std::move(s);
    in.cloud = stream_kind_cloud_;
    in.width = requested_w;
    in.height = requested_h;
    if (have_delivered) {
        in.delivered_width = delivered_w;
        in.delivered_height = delivered_h;
    }
    in.fps_tenths = static_cast<uint32_t>(std::max(0.0, fps) * 10.0 + 0.5);
    in.mbps_tenths = static_cast<uint32_t>(std::max(0.0, mbps) * 10.0 + 0.5);
    in.decoded_frames = sink_.fed();
    in.decoder_errors = sink_.errors();
    const uint64_t dropped = sink_.audio_dropped();
    in.audio_dropped_ms_tenths = static_cast<uint32_t>((dropped * 10 + 24) / 48);
    in.audio_feed_errors = sink_.audio_feed_errors();
    in.video_latency_us = sink_.video_latency_us();
    hud_lines_ = application::format_hud_lines(in, &i18n::tr);
}

// Main thread only, with the worker finished or not touching the stream.
void App::stop_stream() {
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_ = nullptr;
        stream_modern_input_ = false;
        stream_local_coop_ = false;
        active_coop_notice_ = application::InputCoopNotice::None;
        toasts_.dismiss("coop_share");
        toasts_.dismiss("coop_forced_v2");
        toasts_.dismiss("coop_restart");
        input_router_.set_stream_sink({});
        input_router_.set_stream_aggregate_pads(false);
        refresh_input_live_locked();
    }
    remote_pad_.clear();
    pad_buttons_ = 0;
    input_router_.set_remote_buttons(0);
    menu_open_ = false;
    stream_confirm_ = 0;
    stream_dialog_focus_ = 1;
    stream_kind_cloud_ = true;
    stream_console_id_.clear();
    stream_desc_.clear();
    stream_started_ = {};
    hud_lines_.clear();
    drawn_hud_lines_.clear();
    drawn_log_lines_.clear();
    drawn_toast_lines_.clear();
    drew_hud_ = false;
    drew_log_ = false;
    drew_transparent_ = false;
    drew_stream_hint_ = false;
    drew_stall_hint_ = false;
    drew_idle_ = 0;
    stall_hint_pending_ = false;
    stall_hint_shown_ = false;
    stall_hint_until_ = {};
    last_hud_ = {};
    session_overlay_ = false;
    pip_live_ = false;
    pip_paused_ = false;
    app_paused_stream_ = false;
    session_use_case_.stop();
    sink_.close();
    wake_ui();
}

}  // namespace xs::webos::app_detail
