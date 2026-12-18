#pragma once

#include <Ecs/Event.hpp>
#include <WindowManager/WindowManager.hpp>

#include <utility>
#include <vector>

namespace SFT::Engine {

    using KeyboardKey = WindowManager::KeyboardKey;

    enum class ButtonAction : u8 {
        Pressed,
        Released,
    };


    struct WindowEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowEvent event{};
    };

    struct KeyboardEvent {
        WindowManager::WindowId window{};
        i32 key = 0;
        i32 scancode = 0;
        u32 modifiers = 0;
        KeyboardKey key_code = KeyboardKey::Unknown;
        ButtonAction action = ButtonAction::Pressed;
        bool repeat = false;


        u64 timestamp_ns = 0;
        /// The keyboard that produced it.
        WindowManager::WindowEventSource source{};

        /// Returns the current or globally available pressed value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pressed() const noexcept;
        /// Returns the current or globally available released value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool released() const noexcept;

        // -- Modifiers at the moment of this key event --
        //
        // `modifiers` is the `KeyModifiers` state when the key went down or up, the same from every window provider. A modifier key's own
        // event carries its own state: Shift going down has `shift()` true, Shift going up has it false.

        [[nodiscard]] WindowManager::KeyModifiers mods() const noexcept { return static_cast<WindowManager::KeyModifiers>(modifiers); }
        [[nodiscard]] bool has_mod(WindowManager::KeyModifiers flag) const noexcept { return (modifiers & static_cast<u32>(flag)) != 0; }
        /// Either Shift key is held.
        [[nodiscard]] bool shift() const noexcept { return has_mod(WindowManager::KeyModifiers::Shift); }
        [[nodiscard]] bool control() const noexcept { return has_mod(WindowManager::KeyModifiers::Control); }
        [[nodiscard]] bool alt() const noexcept { return has_mod(WindowManager::KeyModifiers::Alt); }
        /// The Windows / Command / Super key.
        [[nodiscard]] bool super_key() const noexcept { return has_mod(WindowManager::KeyModifiers::Super); }
        /// The layout's third-level key (AltGr); on most keyboards it is the right Alt.
        [[nodiscard]] bool alt_gr() const noexcept { return has_mod(WindowManager::KeyModifiers::AltGr); }
        /// Which side, where the provider says (SDL does; GLFW does not, and these stay false).
        [[nodiscard]] bool left_shift() const noexcept { return has_mod(WindowManager::KeyModifiers::ShiftLeft); }
        [[nodiscard]] bool right_shift() const noexcept { return has_mod(WindowManager::KeyModifiers::ShiftRight); }
        [[nodiscard]] bool left_control() const noexcept { return has_mod(WindowManager::KeyModifiers::ControlLeft); }
        [[nodiscard]] bool right_control() const noexcept { return has_mod(WindowManager::KeyModifiers::ControlRight); }
        [[nodiscard]] bool left_alt() const noexcept { return has_mod(WindowManager::KeyModifiers::AltLeft); }
        [[nodiscard]] bool right_alt() const noexcept { return has_mod(WindowManager::KeyModifiers::AltRight); }
        [[nodiscard]] bool left_super() const noexcept { return has_mod(WindowManager::KeyModifiers::SuperLeft); }
        [[nodiscard]] bool right_super() const noexcept { return has_mod(WindowManager::KeyModifiers::SuperRight); }
        /// The locks are on (not "the key is held"): true while Caps Lock is on, whatever else is going on.
        [[nodiscard]] bool caps_lock() const noexcept { return has_mod(WindowManager::KeyModifiers::CapsLock); }
        [[nodiscard]] bool num_lock() const noexcept { return has_mod(WindowManager::KeyModifiers::NumLock); }
        [[nodiscard]] bool scroll_lock() const noexcept { return has_mod(WindowManager::KeyModifiers::ScrollLock); }
    };

    struct TextInputEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowTextInputEvent text{};
        u64 timestamp_ns = 0;
        WindowManager::WindowEventSource source{};
    };


    struct TextEditingEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowTextEditingEvent text{};
        u64 timestamp_ns = 0;
    };

    struct MouseMoveEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowMouseMoveEvent mouse{};
        u64 timestamp_ns = 0;
        /// The mouse, or `EventOrigin::Touch` / `Pen` when the system made this motion from a finger or a pen.
        WindowManager::WindowEventSource source{};
    };

    struct MouseButtonEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowMouseButtonEvent mouse{};
        ButtonAction action = ButtonAction::Pressed;
        u64 timestamp_ns = 0;
        WindowManager::WindowEventSource source{};
        /// The engine made this release itself because the press can no longer end normally (the window lost focus, was minimized or
        /// hidden); `cancelled` tells a UI to drop the interaction instead of treating it as a click.
        bool synthetic = false;
        bool cancelled = false;
    };

    struct MouseWheelEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowMouseWheelEvent wheel{};
        u64 timestamp_ns = 0;
        WindowManager::WindowEventSource source{};
    };

    /// A finger going down, moving, lifting or being cancelled (`kind` is the matching `WindowEventKind::Touch*`).
    struct TouchEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowEventKind kind = WindowManager::WindowEventKind::TouchDown;
        WindowManager::WindowTouchEvent touch{};
        u64 timestamp_ns = 0;
    };

    /// A pen coming into or leaving range, touching or lifting, moving, a barrel button changing, or an axis changing.
    struct PenEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowEventKind kind = WindowManager::WindowEventKind::PenMotion;
        WindowManager::WindowPenEvent pen{};
        u64 timestamp_ns = 0;
    };

    struct WindowStateEvent {
        WindowManager::WindowId window{};
        WindowManager::WindowEventKind kind = WindowManager::WindowEventKind::CloseRequested;
        WindowManager::WindowPosition position{};
        WindowManager::WindowResize resize{};
        u64 timestamp_ns = 0;
    };


    class PlatformEventInbox {
      public:
        /// Adds the supplied value to the end or work queue.
        ///
        /// @param window Window used or affected by the operation.
        /// @param event Event used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void push(WindowManager::WindowId window, WindowManager::WindowEvent event);

        /// Drains the supplied or associated value/state using the supplied arguments and current state.
        ///
        /// @return Returns the current drain value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::vector<WindowEvent> drain() noexcept;

        /// Reports whether this `PlatformEventInbox` contains no elements or payload.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool empty() const noexcept;

      private:
        std::vector<WindowEvent> pending_;
    };

} // namespace SFT::Engine

SFT_ECS_RESOURCE(SFT::Engine::PlatformEventInbox, "sturdy.engine.platform_event_inbox");
SFT_ECS_EVENT(SFT::Engine::WindowEvent, "sturdy.engine.window_event");
SFT_ECS_EVENT(SFT::Engine::KeyboardEvent, "sturdy.engine.keyboard_event");
SFT_ECS_EVENT(SFT::Engine::TextInputEvent, "sturdy.engine.text_input_event");
SFT_ECS_EVENT(SFT::Engine::TextEditingEvent, "sturdy.engine.text_editing_event");
SFT_ECS_EVENT(SFT::Engine::MouseMoveEvent, "sturdy.engine.mouse_move_event");
SFT_ECS_EVENT(SFT::Engine::MouseButtonEvent, "sturdy.engine.mouse_button_event");
SFT_ECS_EVENT(SFT::Engine::MouseWheelEvent, "sturdy.engine.mouse_wheel_event");
SFT_ECS_EVENT(SFT::Engine::TouchEvent, "sturdy.engine.touch_event");
SFT_ECS_EVENT(SFT::Engine::PenEvent, "sturdy.engine.pen_event");
SFT_ECS_EVENT(SFT::Engine::WindowStateEvent, "sturdy.engine.window_state_event");
