#pragma once

#include <Foundation/Foundation.hpp>

#include <Engine/InputEvents.hpp>
#include <Ecs/System.hpp>
#include <Renderer/UI/SpatialNavigator.hpp>
#include <Renderer/UI/UiInput.hpp>
#include <WindowManager/Gamepad.hpp>

#include <functional>
#include <optional>

namespace SFT::Engine {

    class Engine;
    class ScreenUi;
    class UiTree;

    struct UiNavigationConfig {
        bool enabled = true;
        /// The D-pad and the left stick move between controls; South presses the control under the cursor, East sends Escape.
        WindowManager::Gamepads::Button activate = WindowManager::Gamepads::Button::South;
        WindowManager::Gamepads::Button cancel = WindowManager::Gamepads::Button::East;
        bool use_left_stick = true;
        /// A stick past this (0..1, after its dead zone) is a push; held, it repeats.
        f32 stick_threshold = 0.6f;
        f32 repeat_delay_seconds = 0.40f;
        f32 repeat_interval_seconds = 0.12f;
        /// While `activate` is held the stick drags the cursor freely (sliders, scrolling, selections) at this speed in pixels per second.
        f32 drag_speed = 600.0f;
        /// Where the listeners sit among the bus's: lower runs later, so an application's own listener (higher) gets a controller event first
        /// and can consume it to keep navigation out of it.
        i32 listener_priority = -50;
        UI::SpatialNavigatorConfig spatial;
    };

    /// What a navigation needs from a UI: its input (the cursor it drives) and its layout context (where its controls are). Called once per
    /// use; `ScreenUi::navigation()` and `UiTree::with_surface` provide it.
    using UiNavigationSurface = std::function<void(const std::function<void(UI::UiInput &, UI::Context &)> &)>;

    /// The surfaces of a `ScreenUi` or a `UiTree`; the object must outlive the navigation that uses it.
    [[nodiscard]] UiNavigationSurface navigation_surface(ScreenUi &ui);
    [[nodiscard]] UiNavigationSurface navigation_surface(UiTree &tree);

    /// Controller navigation for a UI: moves a cursor between its controls by where they are on screen, presses the one under it, and drags.
    /// It works through the same `UiInput` a mouse drives, so every widget answers it as it answers a mouse, with nothing to add to them.
    ///
    /// It is built on the input bus, so an application keeps control in three ways: its listeners (at a higher priority) can consume any
    /// controller event before navigation sees it; `config().spatial.override_move` decides where a push goes (return a target key, or no move);
    /// and `set_enabled(false)` turns it off. Several navigations can exist (a HUD, a menu tree); give each its own context and activate them as
    /// the application's focus moves.
    class UiNavigation {
      public:
        UiNavigation(Engine &engine, UiNavigationSurface surface, UiNavigationConfig config = {});
        ~UiNavigation();
        UiNavigation(const UiNavigation &) = delete;
        UiNavigation &operator=(const UiNavigation &) = delete;

        [[nodiscard]] UiNavigationConfig &config() noexcept { return config_; }
        void set_enabled(bool enabled) noexcept { config_.enabled = enabled; }
        /// Only events in this bus context drive the navigation (e.g. the context of the menu that is up).
        void set_context(ContextId context);

        /// The control the cursor is on (its element id hash), when it is on one.
        [[nodiscard]] std::optional<u32> current() const noexcept { return current_; }
        /// Moves one step; what a D-pad press does. Returns whether the cursor moved.
        bool move(UI::NavDirection direction);
        /// Presses or releases at the cursor (what `activate` does).
        void activate(bool down);

      private:
        void tick(f32 delta_seconds);
        void install();

        Engine &engine_;
        UiNavigationSurface surface_;
        UiNavigationConfig config_;
        UI::SpatialNavigator navigator_;
        std::optional<u32> current_;
        glm::vec2 cursor_{0.0f};
        bool pressed_ = false;
        bool have_cursor_ = false;
        u32 active_pad_ = 0;
        f32 stick_hold_ = 0.0f;
        f32 stick_next_ = 0.0f;
        std::optional<UI::NavDirection> stick_direction_;
        ContextId context_{};
        ListenerScope listeners_;
        Ecs::SystemHandle system_{};
    };

} // namespace SFT::Engine
