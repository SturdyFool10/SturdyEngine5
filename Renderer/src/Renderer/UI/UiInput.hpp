#pragma once

#include <Foundation/Foundation.hpp>

#include <chrono>
#include <functional>
#include <glm/vec2.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Renderer/UI/Context.hpp>
#include <Renderer/UI/TextEdit.hpp>

namespace SFT::UI {

    /// Everything a UI needs to know about its user, as plain data with no idea where it came from.
    ///
    /// A `UiInput` is fed by whatever the application wants to be the "user" of a UI: window mouse and keyboard
    /// events for an on-screen HUD, a ray cast against a quad in the world for an in-world panel, a gamepad
    /// cursor, a replay file, a test. Feed it as events happen, at any rate; a frame's worth of input is consumed
    /// by `UiSurface::begin_frame` (or by passing `pointer()` / `text_input()` to `Context::begin_layout`
    /// yourself), which then calls `end_frame()`.
    ///
    /// Pointer positions are in the UI's own pixel space (top-left origin, +y down): the extent you lay the UI out
    /// at. `Engine::ScreenUi` supplies window coordinates; `UI::ui_pixel_from_uv` supplies world-surface
    /// coordinates.
    class UiInput {
      public:
        // ---- pointer ----
        void move_pointer(glm::vec2 position) noexcept;
        /// Says what is driving the pointer: a finger or pen (true), or a mouse (false). Set it before the move or press it belongs to.
        /// Touch lifts hover when the finger lifts, can scroll lists by dragging, and needs a wider reach for a double tap.
        void set_pointer_touch(bool touch) noexcept { pointer_.touch = touch; }
        /// Press or release the primary button. A press remembers where it started (drag detection) and counts toward a double click
        /// when it lands near and soon after the one before. `time_seconds` is the event's own timestamp on any monotonic clock; left
        /// out, the clock reads now.
        void set_pointer_down(bool down, f64 time_seconds = -1.0) noexcept;
        /// How close in time and space presses must be to count as one run (a double click). Defaults: 0.5 s, 6 pixels.
        void set_multi_click(f64 interval_seconds, f32 radius_pixels) noexcept {
            multi_click_interval_ = interval_seconds;
            multi_click_radius_ = radius_pixels;
        }
        /// Cancels an in-progress press (the pointer left the surface, focus was lost).
        void cancel_pointer() noexcept;
        void add_scroll(glm::vec2 delta) noexcept;

        // ---- multi-touch and gestures ----
        // The single pointer above stays the primary pointer (the first finger, or a mouse). These are every finger, for widgets that use
        // more than one (a map that pinches, a canvas that rotates), and the gestures a recognizer made from them.

        /// One finger on the surface, in the UI's pixels.
        struct TouchState {
            u64 id = 0;
            glm::vec2 position{0.0f};
            glm::vec2 delta{0.0f};
            f32 pressure = 0.0f;
            bool down = false;
            bool pressed = false;
            bool released = false;
            /// The system took the finger away (a palm): not a release the user meant.
            bool cancelled = false;
        };
        /// What the fingers did this frame, summed over the events fed in since the last frame.
        struct GestureState {
            /// A two-finger pinch: the multiplier this frame (1 = no change) and the size now over the size at the start.
            f32 pinch_scale_delta = 1.0f;
            f32 pinch_scale = 1.0f;
            /// A two-finger twist, radians, clockwise on screen.
            f32 rotation_delta = 0.0f;
            /// One finger dragging (the pointer already follows it): this frame's movement, and the speed at the end of a swipe.
            glm::vec2 pan_delta{0.0f};
            glm::vec2 swipe_velocity{0.0f};
            /// The number of consecutive taps (2 = double tap) on the frame one lands, else 0; `long_press` is true on the frame it fires.
            u32 taps = 0;
            bool long_press = false;
            bool two_finger_tap = false;
            /// Where the gesture is: the finger, or the middle of two.
            glm::vec2 center{0.0f};
            u32 fingers = 0;
        };
        /// Updates a finger (`down` false = lifted). The first finger down also drives the primary pointer if `drive_pointer` is set.
        void set_touch(u64 id, glm::vec2 position, bool down, f32 pressure = 1.0f, bool cancelled = false) noexcept;
        void add_pinch(f32 scale_delta, f32 scale, glm::vec2 center) noexcept;
        void add_rotation(f32 delta_radians, glm::vec2 center) noexcept;
        void add_pan(glm::vec2 delta, glm::vec2 center) noexcept;
        void add_swipe(glm::vec2 velocity) noexcept;
        void add_tap(u32 taps, glm::vec2 position, u32 fingers = 1) noexcept;
        void add_long_press(glm::vec2 position) noexcept;
        [[nodiscard]] const std::vector<TouchState> &touches() const noexcept { return touches_; }
        [[nodiscard]] const GestureState &gesture() const noexcept { return gesture_; }

        // ---- text and editing keys ----
        /// Committed text. Ends any composition in progress.
        void add_text(std::string_view utf8);
        /// IME pre-edit text; an empty string ends the composition.
        void set_composition(std::string_view utf8);
        void press_key(EditKey key);
        void set_shift_held(bool held) noexcept { shift_held_ = held; }
        /// Ctrl / Cmd: enables word-wise movement in text fields.
        void set_word_modifier_held(bool held) noexcept { word_modifier_held_ = held; }

        // ---- reading ----
        [[nodiscard]] bool shift_held() const noexcept { return shift_held_; }
        [[nodiscard]] bool word_modifier_held() const noexcept { return word_modifier_held_; }
        [[nodiscard]] const PointerState &pointer() const noexcept { return pointer_; }
        [[nodiscard]] TextEditInput text_input(std::function<UString()> get_clipboard_text = nullptr,
                                               std::function<void(const UString &)> set_clipboard_text = nullptr) const;

        /// Whether the UI wanted the pointer last frame (over any element, or holding a drag). Games use it to
        /// keep clicks that land on the UI from also reaching the world.
        [[nodiscard]] bool pointer_consumed() const noexcept { return pointer_consumed_; }
        void set_pointer_consumed(bool consumed) noexcept { pointer_consumed_ = consumed; }

        /// Asks the UI to record where its controls are (`Context::interaction_targets`) for a cursor that moves between them. Kept here, not
        /// on the context, so it survives the context being rebuilt.
        void set_collect_targets(bool enabled) noexcept { collect_targets_ = enabled; }
        [[nodiscard]] bool collect_targets() const noexcept { return collect_targets_; }

        /// Clears one-frame transitions (press/release edges, scroll, typed text, key presses).
        void end_frame() noexcept;

        /// The pointer half of `end_frame`: press/release edges and scroll. Done as a frame begins, because the layout
        /// has already been handed the pointer by then.
        void end_pointer_frame() noexcept;

        /// The keyboard half: typed text and edit keys. Done once the frame's widgets have read them -- text fields are
        /// built (and read `text_input()`) *after* `begin_frame`, so clearing it there threw away everything typed.
        void end_text_frame() noexcept;

      private:
        std::vector<TouchState> touches_;
        GestureState gesture_;
        bool collect_targets_ = false;
        PointerState pointer_{};
        f64 last_press_time_ = -1.0e9;
        f64 multi_click_interval_ = 0.5;
        glm::vec2 last_press_position_{0.0f};
        f32 multi_click_radius_ = 6.0f;
        u8 click_run_ = 0;
        bool pointer_consumed_ = false;
        std::string typed_text_;
        std::string composition_text_;
        bool composing_ = false;
        std::vector<EditKey> keys_;
        bool shift_held_ = false;
        bool word_modifier_held_ = false;
    };

} // namespace SFT::UI
