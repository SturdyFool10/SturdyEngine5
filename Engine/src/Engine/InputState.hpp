#pragma once

#include <Engine/EcsEvents.hpp>

#include <Ecs/Resource.hpp>
#include <WindowManager/WindowManager.hpp>

#include <WindowManager/Gamepad.hpp>
#include <WindowManager/GamepadFeatures.hpp>
#include <WindowManager/SteamInput.hpp>

#include <Engine/MotionFusion.hpp>
#include <Engine/TouchGestures.hpp>

#include <WindowManager/ControllerIdentity.hpp>
#include <WindowManager/InputDevices.hpp>

#include <chrono>
#include <map>

#include <algorithm>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace SFT::Engine {

    namespace Gamepads = WindowManager::Gamepads;


    class InputState {
      public:


        /// Performs the begin tick operation for `InputState` using the supplied arguments.
        ///
        /// @note This function does not throw exceptions.
        void begin_tick() noexcept;

        /// Marks every held key as released (reporting each as just released). For a window that lost focus: its key releases go to
        /// whoever has focus now, so without this the keys would stay down forever.
        void release_held_keys() noexcept;

        /// Applies the supplied operation or state to `InputState`.
        ///
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply(const KeyboardEvent &event) noexcept;

        /// Applies the supplied operation or state to `InputState`.
        ///
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply(const TextInputEvent &event) noexcept;

        /// Applies the supplied operation or state to `InputState`.
        ///
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply(const TextEditingEvent &event) noexcept;

        /// Applies the supplied operation or state to `InputState`.
        ///
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply(const MouseMoveEvent &event) noexcept;

        /// Applies the supplied operation or state to `InputState`.
        ///
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply(const MouseButtonEvent &event) noexcept;

        /// Applies the supplied operation or state to `InputState`.
        ///
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void apply(const MouseWheelEvent &event) noexcept;

        /// Performs the key down operation for `InputState` using the supplied arguments.
        ///
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool key_down(KeyboardKey key) const noexcept;
        /// Performs the key just pressed operation for `InputState` using the supplied arguments.
        ///
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool key_just_pressed(KeyboardKey key) const noexcept;
        /// Performs the key just released operation for `InputState` using the supplied arguments.
        ///
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool key_just_released(KeyboardKey key) const noexcept;

        /// The modifier state: Shift, Control, Alt and Super held (and which side, where the provider says), AltGr, and the CapsLock, NumLock and
        /// ScrollLock locks. The locks are whether they are *on*, so Caps Lock stays set while no key is down. This is the live state when the
        /// window system can be asked (SDL), else the state carried by the latest key event, plus the modifier keys seen held.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] WindowManager::KeyModifiers modifiers() const noexcept;
        [[nodiscard]] bool has_modifier(WindowManager::KeyModifiers flag) const noexcept { return (static_cast<u32>(modifiers()) & static_cast<u32>(flag)) != 0; }
        [[nodiscard]] bool shift() const noexcept { return has_modifier(WindowManager::KeyModifiers::Shift); }
        [[nodiscard]] bool control() const noexcept { return has_modifier(WindowManager::KeyModifiers::Control); }
        [[nodiscard]] bool alt() const noexcept { return has_modifier(WindowManager::KeyModifiers::Alt); }
        [[nodiscard]] bool super_key() const noexcept { return has_modifier(WindowManager::KeyModifiers::Super); }
        [[nodiscard]] bool alt_gr() const noexcept { return has_modifier(WindowManager::KeyModifiers::AltGr); }
        /// Caps Lock is on (not "the key is held down").
        [[nodiscard]] bool caps_lock() const noexcept { return has_modifier(WindowManager::KeyModifiers::CapsLock); }
        /// Num Lock is on.
        [[nodiscard]] bool num_lock() const noexcept { return has_modifier(WindowManager::KeyModifiers::NumLock); }
        /// Scroll Lock is on (SDL only).
        [[nodiscard]] bool scroll_lock() const noexcept { return has_modifier(WindowManager::KeyModifiers::ScrollLock); }

        /// One key press, release or repeat this tick, with the modifiers at that moment. In the order they happened, so "Ctrl+Shift+S" is one
        /// event with `control` and `shift` set, not three things to correlate.
        struct KeyEvent {
            WindowManager::KeyboardKey key_code = WindowManager::KeyboardKey::Unknown;
            /// The character keycode and the physical scancode, as the provider reports them.
            i32 key = 0;
            i32 scancode = 0;
            /// `KeyModifiers` bits at the moment of the event.
            u32 modifiers = 0;
            bool pressed = false;
            bool repeat = false;
            /// The keyboard that produced it (see `InputDevices::keyboards()`), 0 when the provider does not say.
            u32 device = 0;
            u64 timestamp_ns = 0;

            [[nodiscard]] bool has(WindowManager::KeyModifiers flag) const noexcept { return (modifiers & static_cast<u32>(flag)) != 0; }
            [[nodiscard]] bool shift() const noexcept { return has(WindowManager::KeyModifiers::Shift); }
            [[nodiscard]] bool control() const noexcept { return has(WindowManager::KeyModifiers::Control); }
            [[nodiscard]] bool alt() const noexcept { return has(WindowManager::KeyModifiers::Alt); }
            [[nodiscard]] bool super_key() const noexcept { return has(WindowManager::KeyModifiers::Super); }
            [[nodiscard]] bool caps_lock() const noexcept { return has(WindowManager::KeyModifiers::CapsLock); }
            [[nodiscard]] bool num_lock() const noexcept { return has(WindowManager::KeyModifiers::NumLock); }
        };
        /// This tick's key events, oldest first.
        [[nodiscard]] std::span<const KeyEvent> key_events() const noexcept { return key_events_; }

        /// Returns the current or globally available text this tick value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::string_view text_this_tick() const noexcept;


        /// Returns the current or globally available composition text value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::string_view composition_text() const noexcept;
        /// Returns the current or globally available composing value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool composing() const noexcept;

        /// Performs the mouse down operation for `InputState` using the supplied arguments.
        ///
        /// @param button `button` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool mouse_down(WindowManager::MouseButton button) const noexcept;
        /// Performs the mouse just pressed operation for `InputState` using the supplied arguments.
        ///
        /// @param button `button` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool mouse_just_pressed(WindowManager::MouseButton button) const noexcept;
        /// Performs the mouse just released operation for `InputState` using the supplied arguments.
        ///
        /// @param button `button` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool mouse_just_released(WindowManager::MouseButton button) const noexcept;

        /// Returns the current or globally available mouse x value, in window coordinates. Multiply by
        /// `WindowSnapshot::pixel_density()` (or use `window_to_framebuffer`) before comparing against
        /// framebuffer pixels, e.g. for `Camera::screen_ray`.
        ///
        /// @return Returns the current mouse x value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 mouse_x() const noexcept;
        /// Returns the current or globally available mouse y value.
        ///
        /// @return Returns the current mouse y value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 mouse_y() const noexcept;


        /// Returns the current or globally available mouse delta x value.
        ///
        /// @return Returns the current mouse delta x value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 mouse_delta_x() const noexcept;
        /// Returns the current or globally available mouse delta y value.
        ///
        /// @return Returns the current mouse delta y value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 mouse_delta_y() const noexcept;
        /// Returns the current or globally available wheel delta x value.
        ///
        /// @return Returns the current wheel delta x value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 wheel_delta_x() const noexcept;
        /// Returns the current or globally available wheel delta y value.
        ///
        /// @return Returns the current wheel delta y value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 wheel_delta_y() const noexcept;

        // -- Touch, pen and gamepads --

        /// A finger. A lifted finger stays listed (with `just_released`) for the tick it lifted in, then disappears.
        struct TouchPoint {
            WindowManager::WindowId window{};
            u64 device = 0;
            u64 finger = 0;
            /// Window coordinates.
            f32 x = 0.0f;
            f32 y = 0.0f;
            /// Movement since the previous tick.
            f32 dx = 0.0f;
            f32 dy = 0.0f;
            f32 pressure = 0.0f;
            bool down = false;
            bool just_pressed = false;
            bool just_released = false;
            /// The system took the touch away (a palm, a gesture): treat it as released without activating anything.
            bool cancelled = false;
            /// What the finger is on: a touchscreen (its position is a point in the window) or a trackpad (it is not).
            WindowManager::TouchSurface surface = WindowManager::TouchSurface::Unknown;
        };

        /// What the player used last, to decide which prompts to show (key caps, a mouse, a finger, a pen, or a pad's glyphs).
        enum class InputKind : u8 { None, Keyboard, Mouse, Touch, Pen, Gamepad };

        struct LastInput {
            InputKind kind = InputKind::None;
            /// The keyboard, mouse or gamepad id (0 when the source does not say).
            u32 device = 0;
            /// Counts up each time the kind or the device changes, so a UI can tell it changed without remembering the last value.
            u64 serial = 0;
            /// A gamepad: the glyphs to show for it (`Gamepads::identify`).
            Gamepads::Identity pad{};
        };

        /// What the player used last. Keyboard, mouse and wheel events the system made from a touch or a pen count as touch or pen, not mouse.
        [[nodiscard]] const LastInput &last_input() const noexcept { return last_input_; }
        /// True when `last_input()` changed this tick (a player picked up another kind of device).
        [[nodiscard]] bool last_input_changed() const noexcept { return last_input_changed_; }
        /// The origin of the mouse events this tick: `Touch` or `Pen` when the system made them from a finger or a pen, so a handler that already
        /// reads the touches can ignore the synthetic mouse. Hardware when there was a real mouse event, or none.
        [[nodiscard]] WindowManager::EventOrigin mouse_origin() const noexcept { return mouse_origin_; }
        [[nodiscard]] bool mouse_from_touch() const noexcept { return mouse_origin_ == WindowManager::EventOrigin::Touch; }
        [[nodiscard]] bool mouse_from_pen() const noexcept { return mouse_origin_ == WindowManager::EventOrigin::Pen; }
        /// The keyboard and the mouse that last produced an event, 0 when no event said.
        [[nodiscard]] u32 last_keyboard() const noexcept { return last_keyboard_; }
        [[nodiscard]] u32 last_mouse() const noexcept { return last_mouse_; }

        /// Gestures recognized on touchscreen fingers this tick (taps, long presses, pans, swipes, pinches, twists).
        [[nodiscard]] std::span<const Gesture> gestures() const noexcept { return gestures_; }
        [[nodiscard]] TouchGestureRecognizer &gesture_recognizer() noexcept { return gesture_recognizer_; }
        [[nodiscard]] const TouchGestureRecognizer &gesture_recognizer() const noexcept { return gesture_recognizer_; }
        /// Runs the recognizer over this tick's touchscreen fingers (the input system calls it once per tick, after the touch events).
        void update_gestures() noexcept;

        /// A pen. It stays listed while in range, and for the tick it left range in.
        struct PenPoint {
            WindowManager::WindowId window{};
            u32 pen = 0;
            f32 x = 0.0f;
            f32 y = 0.0f;
            bool in_range = false;
            /// The tip is on the surface.
            bool down = false;
            bool eraser = false;
            bool just_down = false;
            bool just_up = false;
            /// Pressure 0..1, tilt in degrees, distance 0..1, rotation in degrees, slider 0..1, barrel pressure 0..1.
            f32 pressure = 0.0f;
            f32 x_tilt = 0.0f;
            f32 y_tilt = 0.0f;
            f32 distance = 0.0f;
            f32 rotation = 0.0f;
            f32 slider = 0.0f;
            f32 tangential_pressure = 0.0f;
            /// Bit `n` is barrel button `n + 1`.
            u32 buttons = 0;
        };

        /// One mapped gamepad as it is this tick. The masks hold the buttons that changed since last tick.
        struct GamepadFrame {
            u32 id = 0;
            Gamepads::State state{};
            u32 pressed_this_tick = 0;
            u32 released_this_tick = 0;
            /// What this pad has, read when it was first seen.
            Gamepads::Capabilities capabilities{};
            /// The fingers on the first touchpad (empty when the pad has none).
            std::vector<Gamepads::TouchFinger> touch;
            /// Filled when motion is on (`set_gamepad_motion_enabled`) and the pad has a gyroscope: rad/s, m/s^2, and the fused
            /// orientation. `aim` is the turn this tick, yaw then pitch in radians.
            bool has_motion = false;
            glm::vec3 gyro{0.0f};
            glm::vec3 accel{0.0f};
            glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
            glm::vec2 aim{0.0f};
        };

        void apply(const TouchEvent &event) noexcept;
        void apply(const PenEvent &event) noexcept;

        [[nodiscard]] std::span<const TouchPoint> touches() const noexcept { return touches_; }
        [[nodiscard]] std::span<const PenPoint> pens() const noexcept { return pens_; }

        /// Gamepads are sampled once per tick, only after this is turned on: they start the joystick subsystem.
        void set_gamepads_enabled(bool enabled) noexcept { gamepads_enabled_ = enabled; }
        [[nodiscard]] bool gamepads_enabled() const noexcept { return gamepads_enabled_; }
        /// Reads gyroscopes and accelerometers each tick and fuses them (off by default: the sensors use power on wireless pads).
        void set_gamepad_motion_enabled(bool enabled) noexcept { gamepad_motion_enabled_ = enabled; }
        [[nodiscard]] bool gamepad_motion_enabled() const noexcept { return gamepad_motion_enabled_; }
        /// Connects to Steam Input when the Steam client is there (see `WindowManager/SteamInput.hpp`), and pumps it every tick.
        /// Returns whether Steam Input is available; the engine plays on without it when it is not.
        bool set_steam_input_enabled(bool enabled) noexcept;
        [[nodiscard]] bool steam_input_enabled() const noexcept { return steam_input_enabled_; }
        /// Drives the trigger motors and rumble of pads without adaptive triggers from the effects set with
        /// `Gamepads::set_trigger_effect` (on by default).
        void set_trigger_emulation_enabled(bool enabled) noexcept { trigger_emulation_enabled_ = enabled; }
        /// Samples every mapped gamepad (called by the input system each tick).
        void poll_gamepads() noexcept;
        [[nodiscard]] std::span<const GamepadFrame> gamepads() const noexcept { return gamepad_frames_; }
        /// Devices plugged or unplugged since the previous tick.
        [[nodiscard]] std::span<const Gamepads::Event> gamepad_events() const noexcept { return gamepad_events_; }
        /// The frame of gamepad `id`, or null when it is not connected (or not a mapped gamepad).
        [[nodiscard]] const GamepadFrame *gamepad(u32 id) const noexcept;
        [[nodiscard]] bool gamepad_button_down(u32 id, Gamepads::Button button) const noexcept;
        [[nodiscard]] bool gamepad_button_just_pressed(u32 id, Gamepads::Button button) const noexcept;
        [[nodiscard]] bool gamepad_button_just_released(u32 id, Gamepads::Button button) const noexcept;
        [[nodiscard]] f32 gamepad_axis(u32 id, Gamepads::Axis axis) const noexcept;

      private:
        std::vector<TouchPoint> touches_;
        std::vector<PenPoint> pens_;
        std::vector<KeyEvent> key_events_;
        /// `KeyModifiers` bits: the latest state a key event or the window system reported.
        u32 modifier_bits_ = 0;
        void note_input(InputKind kind, u32 device) noexcept;
        void note_mouse_event(const WindowManager::WindowEventSource &source, bool counts) noexcept;

        LastInput last_input_{};
        bool last_input_changed_ = false;
        WindowManager::EventOrigin mouse_origin_ = WindowManager::EventOrigin::Hardware;
        u32 last_keyboard_ = 0;
        u32 last_mouse_ = 0;
        TouchGestureRecognizer gesture_recognizer_;
        std::vector<Gesture> gestures_;
        std::chrono::steady_clock::time_point last_gesture_update_{};
        std::map<u32, Gamepads::Identity> pad_identities_;
        bool gamepads_enabled_ = false;
        bool gamepad_motion_enabled_ = false;
        bool steam_input_enabled_ = false;
        bool trigger_emulation_enabled_ = true;
        std::chrono::steady_clock::time_point last_gamepad_poll_{};
        std::map<u32, MotionFusion> motion_;
        std::vector<GamepadFrame> gamepad_frames_;
        std::vector<Gamepads::Event> gamepad_events_;

        /// Returns the value or resource currently represented by `InputState`.
        ///
        /// @param bits `bits` value used by the operation.
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] static bool get(const std::vector<bool> &bits, KeyboardKey key) noexcept;
        /// Returns the value or resource currently represented by `InputState`.
        ///
        /// @param bits `bits` value used by the operation.
        /// @param button `button` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] static bool get(const std::vector<bool> &bits, WindowManager::MouseButton button) noexcept;


        static constexpr usize key_count = 0x407;
        std::vector<bool> key_pressed_ = std::vector<bool>(key_count, false);
        std::vector<bool> key_just_pressed_ = std::vector<bool>(key_count, false);
        std::vector<bool> key_just_released_ = std::vector<bool>(key_count, false);
        std::string text_this_tick_;
        std::string composition_text_;
        bool composing_ = false;

        static constexpr usize mouse_button_count = 16;
        std::vector<bool> mouse_pressed_ = std::vector<bool>(mouse_button_count, false);
        std::vector<bool> mouse_just_pressed_ = std::vector<bool>(mouse_button_count, false);
        std::vector<bool> mouse_just_released_ = std::vector<bool>(mouse_button_count, false);

        f32 mouse_x_ = 0.0f;
        f32 mouse_y_ = 0.0f;
        f32 mouse_delta_x_ = 0.0f;
        f32 mouse_delta_y_ = 0.0f;
        f32 wheel_delta_x_ = 0.0f;
        f32 wheel_delta_y_ = 0.0f;
    };

} // namespace SFT::Engine

SFT_ECS_RESOURCE(SFT::Engine::InputState, "sturdy.engine.input_state");
