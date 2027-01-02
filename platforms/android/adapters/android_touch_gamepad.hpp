// Pure C++17 virtual touch gamepad engine, layout geometry, auto-visibility policy and shell swipe
// gesture recognizer. Zero SDL/Android headers so all rules are host-testable.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string_view>
#include <vector>

#include "domain/input.hpp"

namespace xs::android {

using TouchFingerId = int64_t;

enum class TouchVisibility {
    Hidden,     // Startup default (TV-safe) and after physical gamepad input; renders nothing.
    Visible,    // Full virtual gamepad rendered and active.
    Collapsed,  // Only the subtle top-center pull handle is rendered.
};

enum class TouchControlId : uint8_t {
    None = 0,
    LeftStick,
    RightStick,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    A,
    B,
    X,
    Y,
    LB,
    RB,
    LT,
    RT,
    View,
    Menu,
    Guide,
    HideToggle,
    QuickMenu,
    LS,
    RS,
    ShowHandle,
};

enum class TouchControlShape : uint8_t {
    Circle,
    Pill,
};

struct TouchControlSpec {
    TouchControlId id = TouchControlId::None;
    TouchControlShape shape = TouchControlShape::Circle;
    // Normalized [0..1] screen coordinates (origin top-left, Y down).
    float cx = 0.0f;
    float cy = 0.0f;
    float rx = 0.0f;  // Half-width (radius X for circles).
    float ry = 0.0f;  // Half-height (radius Y for circles).
    uint16_t button_bit = 0;
    const char *label = "";
};

struct TouchStickVisual {
    TouchControlId id = TouchControlId::None;
    float base_cx = 0.0f;
    float base_cy = 0.0f;
    float base_rx = 0.0f;
    float base_ry = 0.0f;
    float knob_cx = 0.0f;
    float knob_cy = 0.0f;
    bool active = false;
};

struct TouchPixelRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct TouchSnapshot {
    GamepadState state{};
    bool visible = false;  // True while virtual slot 0 stays attached (Visible or Collapsed).
};

enum class TouchEventKind : uint8_t { Down, Motion, Up };

struct QueuedTouchEvent {
    TouchEventKind kind = TouchEventKind::Down;
    TouchFingerId finger_id = 0;
    float x = 0.0f;
    float y = 0.0f;
};

// Coalesces consecutive Motion events per finger in place and never drops Down/Up events.
class TouchEventQueue {
public:
    static constexpr size_t kMaxMotionEvents = 64;

    void push(TouchEventKind kind, TouchFingerId finger_id, float x, float y);
    std::vector<QueuedTouchEvent> drain();
    size_t size() const { return events_.size(); }

private:
    std::vector<QueuedTouchEvent> events_;
};

// Pure helpers shared by renderer and hit-testing (single source of truth).
TouchPixelRect control_to_pixel_rect(const TouchControlSpec &ctrl, int width, int height);
bool map_touch_to_logical(float nx, float ny, int out_w, int out_h, int logical_w, int logical_h,
                          int &lx, int &ly);
bool is_physical_gamepad_active(const GamepadState &raw);
GamepadState merge_gamepad_state(const GamepadState &physical, const GamepadState &touch);

class AndroidTouchGamepad;
// Syncs touch gamepad collapse-lock and visibility for external display streaming:
// - While streaming && external_display_active: disables HideToggle collapse and forces
//   TouchVisibility::Visible when no physical controller is attached.
// - Otherwise (unless companion_controller_active): restores collapse_enabled(true).
// Returns true when visibility or collapse state changed.
bool sync_external_display_touch_mode(AndroidTouchGamepad &pad, bool streaming_active,
                                      bool external_display_active,
                                      bool physical_pad_attached,
                                      bool companion_controller_active = false);

// Syncs touch gamepad collapse-lock and visibility for Screen::GoogleCastController:
// - While gcast_active: keeps HideToggle disabled unconditionally (never collapses on matte
//   controller canvas), showing touch controls when no physical controller is attached and hiding
//   them when a physical controller is attached.
// - On exit (unless companion_controller_active): restores collapse_enabled(true).
void sync_google_cast_controller_touch_mode(AndroidTouchGamepad &pad, bool gcast_active,
                                            bool physical_pad_attached,
                                            bool companion_controller_active = false);

struct StreamTouchRoute {
    bool shell_modal = false;   // Route touches to shell tap handler (stream menu or controller-lost overlay).
    bool external_bar = false;  // Hit-test external display [Menu] / [End] bar before touch gamepad.
    bool touch_gamepad = false; // Forward remaining touches to AndroidTouchGamepad.
};

// Pure streaming touch-routing decision shared between Android touch dispatch and host tests.
StreamTouchRoute resolve_stream_touch_route(bool menu_open, bool pad_lost_open,
                                            bool idle_warning, bool external_display_active);

class AndroidTouchGamepad {
public:
    static constexpr size_t kMaxFingers = 10;
    static constexpr size_t kControlCount = 21;  // All interactive controls in Visible mode (excludes ShowHandle).
    static constexpr float kStickDeadzone = 0.08f;
    static constexpr int16_t kPhysicalStickThreshold = 8192;   // > 25% of 32767
    static constexpr uint16_t kPhysicalTriggerThreshold = 16384;  // > 25% of 65535

    explicit AndroidTouchGamepad(float aspect = 16.0f / 9.0f);

    void set_aspect(float aspect);
    float aspect() const { return aspect_; }

    TouchVisibility visibility() const { return visibility_; }
    bool is_visible() const { return visibility_ == TouchVisibility::Visible; }
    bool is_collapsed() const { return visibility_ == TouchVisibility::Collapsed; }
    bool has_overlay() const { return visibility_ != TouchVisibility::Hidden; }

    // Monotonic revision bumped whenever visibility, pressed controls or stick knob positions change.
    uint64_t revision() const { return revision_; }

    void finger_down(TouchFingerId id, float nx, float ny);
    void finger_motion(TouchFingerId id, float nx, float ny);
    void finger_up(TouchFingerId id, float nx, float ny);

    // Physical Bluetooth/USB gamepad input hides touch controls immediately and releases all fingers.
    // Returns true if touch visibility changed.
    bool on_physical_gamepad_input(const GamepadState &raw);
    bool on_physical_gamepad_input();

    // Releases all active fingers, buttons and stick deflections without changing TV/touch mode.
    void reset();

    // Explicitly sets visibility (e.g. toggling between Visible and Collapsed or hiding on shutdown).
    void set_visibility(TouchVisibility v);
    // Disables the top-center HideToggle pill and Collapsed mode (used on CompanionController).
    void set_collapse_enabled(bool enabled);
    bool collapse_enabled() const { return collapse_enabled_; }

    // Enables or disables the top-center QuickMenu pill (disabled outside local streaming).
    void set_quick_menu_enabled(bool enabled);
    bool quick_menu_enabled() const { return quick_menu_enabled_; }

    // Atomically consumes a pending 1-tap QuickMenu request triggered on finger-up.
    bool take_quick_menu_requested();

    GamepadState current_state() const { return state_; }
    TouchSnapshot snapshot() const { return {state_, has_overlay()}; }

    bool is_control_pressed(TouchControlId id) const;

    const std::array<TouchControlSpec, kControlCount> &controls() const { return controls_; }
    const TouchControlSpec &show_handle() const { return show_handle_; }
    const TouchControlSpec &collapsed_quick_menu() const { return collapsed_quick_menu_; }
    std::array<TouchStickVisual, 2> stick_visuals() const;

private:
    struct ActiveFinger {
        bool active = false;
        TouchFingerId id = 0;
        TouchControlId control = TouchControlId::None;
        float x = 0.0f;
        float y = 0.0f;
    };

    struct StickZone {
        float x_min = 0.0f;
        float y_min = 0.0f;
        float x_max = 0.0f;
        float y_max = 0.0f;
    };

    void rebuild_layout();
    void recompute_state();
    TouchControlId hit_test_visible(float nx, float ny) const;
    static bool hit_control(const TouchControlSpec &c, float nx, float ny, float pad_scale);
    static void compute_stick_output(const TouchControlSpec &stick, float x, float y,
                                       int16_t &out_x, int16_t &out_y,
                                       float &knob_cx, float &knob_cy);
    ActiveFinger *find_finger(TouchFingerId id);
    const ActiveFinger *find_finger(TouchFingerId id) const;
    const TouchControlSpec *find_control_spec(TouchControlId id) const;
    bool control_held(TouchControlId id) const;
    void bump_revision() { ++revision_; }

    float aspect_ = 16.0f / 9.0f;
    TouchVisibility visibility_ = TouchVisibility::Hidden;
    bool collapse_enabled_ = true;
    bool quick_menu_enabled_ = true;
    std::atomic<bool> quick_menu_requested_{false};
    std::array<TouchControlSpec, kControlCount> controls_{};
    TouchControlSpec show_handle_{};
    TouchControlSpec collapsed_quick_menu_{};
    StickZone left_stick_zone_{};
    StickZone right_stick_zone_{};
    std::array<ActiveFinger, kMaxFingers> fingers_{};
    GamepadState state_{};
    std::array<TouchStickVisual, 2> stick_visuals_{};
    uint64_t revision_ = 0;
};

// Shell menu touch gesture recognizer: distinguishes taps (< kTapSlopLogical), continuous
// vertical drag-scrolls (incremental ScrollDelta + ScrollEnd), and horizontal swipes (>= 60px).
enum class ShellGestureKind : uint8_t {
    None = 0,
    Tap,
    ScrollDelta,
    ScrollEnd,
    SwipeUp,
    SwipeDown,
    SwipeLeft,
    SwipeRight,
};

struct ShellGestureEvent {
    ShellGestureKind kind = ShellGestureKind::None;
    int x = 0;
    int y = 0;
    float dy = 0.0f;  // Incremental vertical motion in logical px (negative = finger up -> scroll down).
};

class ShellTouchGesture {
public:
    static constexpr float kTapSlopLogical = 16.0f;
    static constexpr float kSwipeThresholdPx = 60.0f;

    void on_down(TouchFingerId id, int lx, int ly);
    ShellGestureEvent on_motion(TouchFingerId id, int lx, int ly);
    ShellGestureEvent on_up(TouchFingerId id, int lx, int ly);
    void reset();
    bool active() const { return active_; }
    bool dragging() const { return active_ && mode_ == Mode::VerticalScroll; }

private:
    enum class Mode : uint8_t { Pending = 0, VerticalScroll, HorizontalSwipe };

    bool active_ = false;
    TouchFingerId finger_id_ = 0;
    int down_x_ = 0;
    int down_y_ = 0;
    int last_x_ = 0;
    int last_y_ = 0;
    int horiz_anchor_x_ = 0;
    Mode mode_ = Mode::Pending;
    bool moved_past_slop_ = false;
};

// Suppresses forwarding touches to AndroidTouchGamepad across a Stream Quick Menu close
// (menu_open: true -> false) until all active fingers have lifted AND at least one post-close
// frame has presented. Prevents 1-frame close lag and swipe-dismiss leakage into game controls.
class StreamMenuTouchBarrier {
public:
    static constexpr size_t kMaxFingers = AndroidTouchGamepad::kMaxFingers;

    void reset();
    // Called before processing a drained touch batch: records menu open/close transitions and
    // arms the barrier on true -> false without clearing an active barrier before pre-present
    // swap-wait events are processed.
    void begin_batch(bool menu_open);
    // Called after processing a drained batch (including empty batches): clears an active
    // barrier once all fingers have lifted AND at least one post-close frame has presented.
    void finish_batch(bool menu_open, bool post_close_frame_presented);
    void sync(bool menu_open, bool post_close_frame_presented);
    // Records a streaming (!menu_open) touch event and returns true when the barrier swallows it.
    bool consume_if_blocked(TouchEventKind kind, TouchFingerId id);
    void note_touch(TouchEventKind kind, TouchFingerId id);
    bool blocked() const { return barrier_active_; }
    int active_finger_count() const;

private:
    bool prev_menu_open_ = false;
    bool barrier_active_ = false;
    std::array<bool, kMaxFingers> slot_used_{};
    std::array<TouchFingerId, kMaxFingers> slot_id_{};
};

}  // namespace xs::android
