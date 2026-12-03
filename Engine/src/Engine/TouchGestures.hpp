#pragma once

#include <Foundation/Foundation.hpp>

#include <map>
#include <span>
#include <vector>

namespace SFT::Engine {

    /// What a touchscreen player did with their fingers, recognized from the raw touches: taps (single, double, triple), a long press, a
    /// one-finger pan with a swipe at the end when it was quick, a two-finger pinch and twist, and a two-finger tap. Only fingers on a
    /// touchscreen feed it (a trackpad's fingers are not a gesture on the window), so a laptop's trackpad never pinches your map.
    enum class GestureKind : u8 {
        /// A quick touch that barely moved. `taps` counts consecutive ones (2 = a double tap).
        Tap,
        /// A touch held still for `long_press_seconds`; sent once, while the finger is still down.
        LongPress,
        PanBegin,
        /// One finger dragging; `dx`, `dy` is this tick's movement, `vx`, `vy` the speed in pixels per second.
        Pan,
        PanEnd,
        /// A pan that ended fast: `vx`, `vy` is the speed it left at.
        Swipe,
        /// Two fingers moving apart or together; `scale` is the size now over the size when they went down, `scale_delta` the change this tick.
        Pinch,
        /// Two fingers turning; `rotation` is the angle since they went down (radians, clockwise on screen), `rotation_delta` this tick's.
        Rotate,
        /// Two fingers tapped together.
        TwoFingerTap,
    };

    struct Gesture {
        GestureKind kind = GestureKind::Tap;
        /// Where: the finger, or the middle of two.
        f32 x = 0.0f;
        f32 y = 0.0f;
        f32 dx = 0.0f;
        f32 dy = 0.0f;
        f32 vx = 0.0f;
        f32 vy = 0.0f;
        f32 scale = 1.0f;
        f32 scale_delta = 0.0f;
        f32 rotation = 0.0f;
        f32 rotation_delta = 0.0f;
        u32 taps = 0;
        u32 fingers = 0;
    };

    struct GestureConfig {
        /// A tap moves less than this many pixels and lasts less than `tap_max_seconds`.
        f32 tap_max_distance = 14.0f;
        f32 tap_max_seconds = 0.30f;
        /// Another tap this soon and this near the last one counts toward the same multi-tap.
        f32 multi_tap_seconds = 0.35f;
        f32 multi_tap_distance = 48.0f;
        f32 long_press_seconds = 0.50f;
        /// A touch that moves this far is a pan, not a tap.
        f32 pan_start_distance = 12.0f;
        /// A pan that ends faster than this (pixels per second) is also a swipe.
        f32 swipe_min_speed = 700.0f;
        /// A twist smaller than this (radians) is not reported, so a pinch does not wobble.
        f32 rotate_threshold = 0.05f;
    };

    /// One finger as the input state has it this tick.
    struct GestureFinger {
        u64 id = 0;
        f32 x = 0.0f;
        f32 y = 0.0f;
        bool down = false;
        bool just_pressed = false;
        bool just_released = false;
        bool cancelled = false;
    };

    class TouchGestureRecognizer {
      public:
        TouchGestureRecognizer() = default;
        explicit TouchGestureRecognizer(const GestureConfig &config) noexcept : config_(config) {}

        void set_config(const GestureConfig &config) noexcept { config_ = config; }
        [[nodiscard]] const GestureConfig &config() const noexcept { return config_; }

        /// One tick of fingers. Gestures it finishes or advances are appended to `out`.
        void update(std::span<const GestureFinger> fingers, f32 delta_seconds, std::vector<Gesture> &out);
        void reset() noexcept;

      private:
        struct Track {
            f32 start_x = 0.0f;
            f32 start_y = 0.0f;
            f32 x = 0.0f;
            f32 y = 0.0f;
            /// Where it was at the previous update, for this tick's movement.
            f32 prev_x = 0.0f;
            f32 prev_y = 0.0f;
            f32 vx = 0.0f;
            f32 vy = 0.0f;
            f32 down_time = 0.0f;
        };
        enum class Mode : u8 { Idle, Pending, Panning, Multi, Ignored };

        GestureConfig config_{};
        std::map<u64, Track> tracks_;
        Mode mode_ = Mode::Idle;
        f32 clock_ = 0.0f;
        bool long_press_sent_ = false;
        // The last tap, for counting multi-taps.
        f32 last_tap_time_ = -1.0e9f;
        f32 last_tap_x_ = 0.0f;
        f32 last_tap_y_ = 0.0f;
        u32 last_tap_count_ = 0;
        // Two-finger gesture state.
        u64 pair_[2] = {0, 0};
        f32 pair_start_distance_ = 1.0f;
        f32 pair_start_angle_ = 0.0f;
        f32 pair_scale_ = 1.0f;
        f32 pair_rotation_ = 0.0f;
        f32 pair_start_time_ = 0.0f;
        f32 pair_travel_ = 0.0f;
    };

} // namespace SFT::Engine
