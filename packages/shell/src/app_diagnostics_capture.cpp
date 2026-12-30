#include "tv_app.hpp"

namespace xs::tv::app_detail {

// Queued by the local bridge poll; completed in draw() while the frame is rendered.
void App::request_ui_screenshot(std::function<void(diagnostics::DiagnosticImage, std::string)> done) {
    if (pending_ui_screenshot_) {
        done({}, "another UI screenshot is already pending");
        return;
    }
    pending_ui_screenshot_ = std::move(done);
    wake_ui();
}

namespace {
bool is_shell_account_screen(App::Screen s) {
    return s == App::Screen::Home || s == App::Screen::Library || s == App::Screen::Consoles ||
           s == App::Screen::GameDetail;
}
}  // namespace

// Full TV/NDL composite capture via webOS executeOneShot when available. Refuses screens
// that can expose credentials, account chips, device addresses or raw log panels.
diagnostics::DiagnosticImage App::capture_full_screenshot(std::string &error) {
    application::ScreenshotRefusalInput refusal;
    {
        std::lock_guard<std::mutex> lock(m_);
        refusal.is_sign_in = (screen_ == Screen::SignIn);
        refusal.is_pair = (screen_ == Screen::Pair);
        refusal.is_shell_account_screen = is_shell_account_screen(screen_);
        refusal.log_overlay_visible = (screen_ == Screen::Busy && busy_show_log_) ||
                                      (screen_ == Screen::Error && err_show_log_) ||
                                      (screen_ == Screen::Streaming && settings_.logs != 0);
        refusal.companion_tv_pair_open = tv_pair_modal_.open;
        refusal.companion_tv_approval_open = tv_approval_modal_.open;
        refusal.companion_cast_open = cast_modal_.open;
        refusal.google_cast_open = google_cast_modal_.open;
    }
    if (const char *reason = application::screenshot_refusal_reason(refusal, true)) {
        error = reason;
        return {};
    }
    diagnostics::DiagnosticImage img;
    img.mode = "full";
    img.mime = "image/png";
    int capture_w = 0, capture_h = 0;
    if (!platform_.capture_full_screen(img.bytes, capture_w, capture_h, error)) return img;
    if (!diagnostics::png_dimensions(img.bytes, img.width, img.height)) {
        img.width = capture_w;
        img.height = capture_h;
    }
    img.note = "webOS capture service composite (SCREEN_WITH_SOURCE_VIDEO); verify NDL plane on the dev TV and "
               "redact before publishing";
    return img;
}

void App::mask_pixel_rect(std::vector<uint8_t> &pixels, int w, int h, int lx, int ly, int lw, int lh) {
    int logic_w = std::max(1, ui_.width());
    int logic_h = std::max(1, ui_.height());
    int x0 = std::clamp(lx * w / logic_w, 0, w);
    int y0 = std::clamp(ly * h / logic_h, 0, h);
    int x1 = std::clamp((lx + lw) * w / logic_w, 0, w);
    int y1 = std::clamp((ly + lh) * h / logic_h, 0, h);
    for (int y = y0; y < y1; y++) {
        uint8_t *row = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        for (int x = x0; x < x1; x++) {
            row[x * 4 + 0] = 10;
            row[x * 4 + 1] = 12;
            row[x * 4 + 2] = 16;
            row[x * 4 + 3] = 255;
        }
    }
}

// Reads back the rendered frame before SDL_RenderPresent for dev-only UI screenshots.
// Redacts/refuses screens that can expose credentials, account chips or device addresses.
void App::capture_pending_ui_screenshot(App::Screen screen) {
    if (!pending_ui_screenshot_) return;
    auto done = std::move(pending_ui_screenshot_);
    pending_ui_screenshot_ = nullptr;
    auto fail = [&](const std::string &err) { done({}, err); };
    application::ScreenshotRefusalInput refusal;
    {
        std::lock_guard<std::mutex> lock(m_);
        refusal.is_sign_in = (screen == Screen::SignIn);
        refusal.is_pair = (screen == Screen::Pair);
        refusal.is_shell_account_screen = is_shell_account_screen(screen);
        refusal.log_overlay_visible = (screen == Screen::Busy && busy_show_log_) ||
                                      (screen == Screen::Error && err_show_log_) ||
                                      (screen == Screen::Streaming && settings_.logs != 0);
        refusal.companion_tv_pair_open = tv_pair_modal_.open;
        refusal.companion_tv_approval_open = tv_approval_modal_.open;
        refusal.companion_cast_open = cast_modal_.open;
        refusal.google_cast_open = google_cast_modal_.open;
    }
    if (const char *reason = application::screenshot_refusal_reason(refusal, false)) {
        fail(reason);
        return;
    }
    SDL_Renderer *ren = ui_.renderer();
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(ren, &w, &h);
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        fail("unsupported renderer output size");
        return;
    }
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    if (SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), w * 4) != 0) {
        fail(std::string("SDL_RenderReadPixels: ") + SDL_GetError());
        return;
    }
    std::string note = "SDL UI readback (NDL video plane not included; transparent PiP hole is intentional)";
    const bool shell_screen = is_shell_account_screen(screen);
    if (shell_screen || screen == Screen::Settings) {
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        note += "; preview placeholder text identity unmasked (avatar retained)";
#else
        const int right = ui_.width() - ui::tok::kMargin;
        mask_pixel_rect(pixels, w, h, right - ui::tok::scaled(300), ui::tok::scaled(16),
                        ui::tok::scaled(316), ui::tok::scaled(68));
        if (shell_screen && shell_.overlay == screens::Overlay::Guide) {
            mask_pixel_rect(pixels, w, h, ui::tok::kGuideX, ui::tok::kGuideY, ui::tok::kGuideW,
                            ui::tok::kGuideMaskH);
        }
        if (shell_screen && shell_.overlay == screens::Overlay::Profile) {
            const int px = ui_.width() - ui::tok::kProfileRight - ui::tok::kProfileW;
            const int ph = std::max(ui::tok::kProfileMaskH, ui_.height() - 2 * ui::tok::kProfileTop);
            mask_pixel_rect(pixels, w, h, px, ui::tok::kProfileTop, ui::tok::kProfileW, ph);
        }
        note += "; account chip masked";
#endif
    }
    std::vector<uint8_t> bmp = diagnostics::encode_bmp_rgba(pixels.data(), w, h);
    if (bmp.empty()) {
        fail("BMP encoding failed");
        return;
    }
    diagnostics::DiagnosticImage img;
    img.mode = "ui";
    img.mime = "image/bmp";
    img.width = w;
    img.height = h;
    img.bytes = std::move(bmp);
    img.note = std::move(note);
    done(std::move(img), "");
}

}  // namespace xs::tv::app_detail
