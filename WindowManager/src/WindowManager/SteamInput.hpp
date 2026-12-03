#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <array>
#include <optional>
#include <string>
#include <vector>
#pragma endregion

#include <WindowManager/GamepadFeatures.hpp>

// Steam Input, reached at run time: the engine never links the Steamworks SDK. `attach` finds the Steam client library the
// process already has (or loads one from `library_path`), so a build with no Steam at all behaves exactly as before, and a
// game that ships on Steam gets action sets, per-pad action bindings the player can change in Steam's overlay, glyphs for
// whatever the player is holding, and the output features Steam drives itself (DualSense trigger effects, lights, HD rumble).
//
// Two ways to use it, and they combine:
//   - Pads still arrive through `Gamepads::` (SDL reads the virtual pad Steam presents), and `Gamepads::set_trigger_effect`,
//     `set_lightbar` and rumble are sent through Steam for a pad Steam owns.
//   - Games with a Steam Input action manifest read `action_*` for the actions the player bound.
//
// The flat-API declarations here were written from the public Steamworks headers; they have not been run against a Steam
// client in this tree. The interface version is found by trying the accessor names from the newest down.
namespace SFT::WindowManager::SteamInput {

    using Handle = u64;
    using ActionSetHandle = u64;
    using ActionHandle = u64;

    struct Options {
        /// The Steam client library to load when none is loaded yet ("libsteam_api.so", "steam_api64.dll"); empty = the
        /// platform's usual name next to the executable.
        std::string library_path;
        /// Call `SteamAPI_Init` ourselves. Leave off when the game does (almost always).
        bool init_steam = false;
        /// Let the game call `run_frame` itself (the engine's input system does by default).
        bool explicit_run_frame = true;
    };

    /// Connects to Steam Input. Returns false (and stays inert) when the Steam client library is not there or Steam is not
    /// running; every other function then does nothing and returns its empty result. Safe to call again.
    [[nodiscard]] bool attach(const Options &options = {}) noexcept;
    [[nodiscard]] bool available() noexcept;
    void detach() noexcept;
    /// Pulls Steam's latest state; once per frame.
    void run_frame() noexcept;

    enum class InputType : u8 {
        Unknown,
        SteamController,
        Xbox360,
        XboxOne,
        GenericGamepad,
        Ps4,
        AppleMfi,
        AndroidGamepad,
        SwitchJoyConPair,
        SwitchJoyConSingle,
        SwitchPro,
        Mobile,
        Ps3,
        Ps5,
        SteamDeck,
    };

    struct Controller {
        Handle handle = 0;
        InputType type = InputType::Unknown;
        /// The XInput-style slot Steam's virtual pad took, or -1.
        i32 gamepad_index = -1;
    };

    [[nodiscard]] std::vector<Controller> controllers() noexcept;

    /// Whether Steam owns the SDL pad `sdl_id` (it is Steam's virtual pad), and the handle if it does.
    [[nodiscard]] std::optional<Handle> handle_for_gamepad(u32 sdl_id) noexcept;

    // -- Actions --

    [[nodiscard]] ActionSetHandle action_set(const std::string &name) noexcept;
    [[nodiscard]] ActionHandle digital_action(const std::string &name) noexcept;
    [[nodiscard]] ActionHandle analog_action(const std::string &name) noexcept;
    /// Makes `set` (and `layers`, which stack on it) current for `controller`; 0 for every controller.
    void activate_action_set(Handle controller, ActionSetHandle set) noexcept;
    void activate_action_set_layer(Handle controller, ActionSetHandle layer) noexcept;
    void deactivate_action_set_layer(Handle controller, ActionSetHandle layer) noexcept;

    struct DigitalAction {
        bool active = false;
        bool pressed = false;
    };
    struct AnalogAction {
        bool active = false;
        f32 x = 0.0f;
        f32 y = 0.0f;
    };
    [[nodiscard]] DigitalAction read_digital(Handle controller, ActionHandle action) noexcept;
    [[nodiscard]] AnalogAction read_analog(Handle controller, ActionHandle action) noexcept;

    /// Where the player put `action` on this controller, as the strings Steam shows ("A", "Cross", "Right Trigger", ...).
    [[nodiscard]] std::vector<std::string> action_origin_names(Handle controller, ActionSetHandle set, ActionHandle action, bool analog) noexcept;
    /// A PNG file of the glyph for the first origin of `action`, or empty.
    [[nodiscard]] std::string action_glyph_path(Handle controller, ActionSetHandle set, ActionHandle action, bool analog, bool large) noexcept;
    /// Opens Steam's binding screen for the controller (or the first one when 0). Returns whether it opened.
    bool show_binding_panel(Handle controller) noexcept;

    // -- Output --

    bool rumble(Handle controller, f32 left, f32 right, f32 left_trigger, f32 right_trigger, u32 duration_ms) noexcept;
    bool set_led(Handle controller, u8 red, u8 green, u8 blue) noexcept;
    bool reset_led(Handle controller) noexcept;
    /// Both triggers at once; an `Off` effect turns that side off. False when Steam does not support trigger effects here (a
    /// non-PlayStation pad, or an older client).
    bool set_trigger_effects(Handle controller, const Gamepads::TriggerEffect &left, const Gamepads::TriggerEffect &right) noexcept;

    struct Motion {
        /// Orientation (quaternion x, y, z, w), acceleration in g and angular velocity in deg/s.
        std::array<f32, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f};
        std::array<f32, 3> acceleration{};
        std::array<f32, 3> angular_velocity{};
    };
    [[nodiscard]] std::optional<Motion> motion(Handle controller) noexcept;

    /// `Gamepads::` helpers: route an output to Steam when it owns the pad. Each returns false when it did not handle the call, so
    /// the caller falls through to SDL.
    [[nodiscard]] bool route_trigger_effect(u32 sdl_id, Gamepads::TriggerSide side, const Gamepads::TriggerEffect &effect) noexcept;
    [[nodiscard]] bool route_led(u32 sdl_id, u8 red, u8 green, u8 blue) noexcept;
    /// Rumble, including the impulse triggers, for a pad Steam owns.
    [[nodiscard]] bool route_rumble(u32 sdl_id, f32 left, f32 right, f32 left_trigger, f32 right_trigger, u32 duration_ms) noexcept;
    /// The motion Steam reports for a pad it owns (Steam Deck, Steam Controller, DualSense through Steam), for pads whose virtual SDL pad has
    /// no gyroscope. `nullopt` for a pad Steam does not own.
    [[nodiscard]] std::optional<Motion> route_motion(u32 sdl_id) noexcept;
    /// The Steam Input controller the SDL pad is, and the SDL pad a Steam controller is (by the virtual pad's handle): both directions.
    [[nodiscard]] std::optional<u32> gamepad_for_handle(Handle controller) noexcept;

    /// The bytes of Steam's `ScePadTriggerEffectParam` for two trigger effects, 120 of them. Exposed for tests.
    [[nodiscard]] std::array<u8, 120> encode_trigger_param(const Gamepads::TriggerEffect &left, const Gamepads::TriggerEffect &right) noexcept;

} // namespace SFT::WindowManager::SteamInput
