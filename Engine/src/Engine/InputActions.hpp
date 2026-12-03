#pragma once

#include <Foundation/Foundation.hpp>

#include <WindowManager/Gamepad.hpp>
#include <WindowManager/GamepadFeatures.hpp>

#include <glm/vec2.hpp>

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace SFT::Engine {

    class InputState;

    /// Named actions bound to controls on any pad, however it is laid out: a mapped gamepad's buttons and axes, or the raw
    /// buttons, axes and hats of anything else (flight sticks, wheels, pedals, arcade boards, odd pads no database knows). A
    /// player can rebind any of it at run time (`begin_capture`), and the bindings save to and load from text.
    ///
    /// Actions are device-agnostic by default (any pad drives them); a binding can be limited to one device or one family.
    namespace Actions {

        namespace Gamepads = WindowManager::Gamepads;

        /// One physical control.
        struct Control {
            enum class Kind : u8 {
                None,
                /// A standard-layout button (`Gamepads::Button`).
                Button,
                /// A standard-layout axis (`Gamepads::Axis`): sticks -1..1, triggers 0..1.
                Axis,
                /// Button `index` of a device with no standard mapping (or the hardware view of a mapped one).
                RawButton,
                RawAxis,
                /// A direction of hat `index`: `direction` is 1 up, 2 right, 4 down, 8 left.
                RawHat,
                /// A finger on a touchpad: `index` is the touchpad, `direction` 0 = x, 1 = y (0..1 across the pad).
                TouchpadAxis,
            };

            Kind kind = Kind::None;
            u32 index = 0;
            u8 direction = 0;
            /// Axes: 0 uses the whole -1..1 range, +1 only the positive half, -1 only the negative half (each as 0..1).
            i8 half = 0;
            bool invert = false;
            /// Raw axes: the range the hardware reaches, mapped onto -1..1 (many wheels and pedals do not span the full range).
            f32 range_min = -1.0f;
            f32 range_max = 1.0f;

            friend bool operator==(const Control &, const Control &) noexcept = default;
        };

        /// A standard-layout button or axis as a `Control`. `half` +1/-1 takes only the positive/negative half of an axis.
        [[nodiscard]] inline Control button_control(Gamepads::Button button) noexcept {
            return Control{.kind = Control::Kind::Button, .index = static_cast<u32>(button)};
        }
        [[nodiscard]] inline Control axis_control(Gamepads::Axis axis, i8 half = 0) noexcept {
            return Control{.kind = Control::Kind::Axis, .index = static_cast<u32>(axis), .half = half};
        }

        /// Which devices a binding listens to.
        struct DeviceFilter {
            /// 0 = any device; otherwise the device id.
            u32 device = 0;
            /// Any family when `Unknown`.
            Gamepads::Family family = Gamepads::Family::Unknown;

            friend bool operator==(const DeviceFilter &, const DeviceFilter &) noexcept = default;
        };

        struct Binding {
            Control control;
            DeviceFilter filter;
            /// Multiplies the control's value (a negative scale flips an axis).
            f32 scale = 1.0f;

            friend bool operator==(const Binding &, const Binding &) noexcept = default;
        };

        enum class Kind : u8 {
            /// Down or up, with press and release edges.
            Button,
            /// One value, -1..1.
            Axis1D,
            /// A stick: x and y, with a radial dead zone.
            Axis2D,
        };

        struct Action {
            /// An action with the usual defaults; set the rest by assignment.
            [[nodiscard]] static Action make(std::string name, Kind kind) {
                Action action;
                action.name = std::move(name);
                action.kind = kind;
                return action;
            }

            std::string name;
            Kind kind = Kind::Button;
            /// Button and Axis1D: the controls. The strongest one wins.
            std::vector<Binding> bindings;
            /// Axis2D: the controls for each direction (a pair of sticks axes is one `x` and one `y` binding).
            std::vector<Binding> x_bindings;
            std::vector<Binding> y_bindings;
            /// Values below this read as zero and the rest is stretched over 0..1; radial for Axis2D.
            f32 dead_zone = 0.12f;
            /// Values past this (after the dead zone) read as 1: where a worn stick stops reaching the corner.
            f32 outer_zone = 0.98f;
            /// A power curve over the value's magnitude: 1 linear, above 1 gentler near the center.
            f32 curve = 1.0f;
            /// Button actions bound to analog controls press above `press_threshold` and let go below `release_threshold`.
            f32 press_threshold = 0.5f;
            f32 release_threshold = 0.4f;
        };

        /// One device's controls this tick. Build it from the engine's input state (`snapshot`) or by hand for a test.
        struct DeviceSnapshot {
            u32 id = 0;
            Gamepads::DeviceKind kind = Gamepads::DeviceKind::Unknown;
            bool mapped = false;
            Gamepads::State state{};
            Gamepads::RawState raw{};
            /// One list of fingers per touchpad.
            std::vector<std::vector<Gamepads::TouchFinger>> touchpads;
        };

        /// What `ActionMap::update` last computed for an action.
        struct ActionState {
            bool down = false;
            bool just_pressed = false;
            bool just_released = false;
            /// Axis1D: the value; Button: 0 or 1.
            f32 value = 0.0f;
            f32 x = 0.0f;
            f32 y = 0.0f;
        };

        /// What a rebind capture found.
        struct Captured {
            Control control;
            u32 device = 0;
            Gamepads::DeviceKind device_kind = Gamepads::DeviceKind::Unknown;
        };

        /// The value of `control` on `device`, before dead zones and scale: 0..1 for buttons, -1..1 for axes (the half a
        /// `Control::half` selects is already taken, 0..1).
        [[nodiscard]] f32 read_control(const Control &control, const DeviceSnapshot &device) noexcept;

        class ActionMap {
          public:
            ActionMap() = default;

            /// Adds (or replaces, by name) an action. Fails for an empty name.
            std::expected<void, std::string> define(Action action);
            /// Adds a binding to an action. Fails for an unknown action.
            std::expected<void, std::string> bind(std::string_view action, const Binding &binding);
            /// Axis2D: binds the x or y direction.
            std::expected<void, std::string> bind_axis(std::string_view action, bool y, const Binding &binding);
            /// Removes every binding of `action` equal to `binding`; returns how many went.
            usize unbind(std::string_view action, const Binding &binding);
            void clear_bindings(std::string_view action);
            void remove(std::string_view action);
            [[nodiscard]] const Action *find(std::string_view action) const noexcept;
            [[nodiscard]] std::span<const Action> actions() const noexcept { return actions_; }

            /// The standard layout every game starts from: Move / Look sticks, Jump (South), Confirm (South), Cancel (East),
            /// Fire / Aim triggers, the d-pad and shoulders.
            static ActionMap standard_layout();

            /// Computes every action from the devices this tick. `delta_seconds` is not needed for the maths, only for hold timing
            /// (`held_seconds`).
            void update(std::span<const DeviceSnapshot> devices, f32 delta_seconds) noexcept;
            /// Same, reading the input state the engine fills each tick (and the raw state of any device a raw binding names).
            void update(const InputState &input, f32 delta_seconds) noexcept;

            [[nodiscard]] ActionState state(std::string_view action) const noexcept;
            [[nodiscard]] bool down(std::string_view action) const noexcept { return state(action).down; }
            [[nodiscard]] bool pressed(std::string_view action) const noexcept { return state(action).just_pressed; }
            [[nodiscard]] bool released(std::string_view action) const noexcept { return state(action).just_released; }
            [[nodiscard]] f32 value(std::string_view action) const noexcept { return state(action).value; }
            [[nodiscard]] glm::vec2 vector2(std::string_view action) const noexcept;
            /// How long a button action has been held, seconds (0 when up).
            [[nodiscard]] f32 held_seconds(std::string_view action) const noexcept;
            /// The device that drove the action most strongly this tick (for prompts and for picking the active player), or 0.
            [[nodiscard]] u32 last_device(std::string_view action) const noexcept;

            // -- Rebinding --

            /// Starts listening: the next control any device moves (a button pressed, an axis pushed past `threshold` from where it
            /// rested when listening began) is captured.
            void begin_capture(f32 threshold = 0.6f) noexcept;
            void cancel_capture() noexcept;
            [[nodiscard]] bool capturing() const noexcept { return capturing_; }
            /// Feeds the devices; returns the control once the player has moved one, ending the capture.
            std::optional<Captured> poll_capture(std::span<const DeviceSnapshot> devices) noexcept;

            // -- Saving --

            /// One `action|name|kind|dead_zone|outer_zone|curve|press|release` line per action, then one
            /// `bind|name|slot|control|index|direction|half|invert|min|max|device|family|scale` line per binding (slot b, x or y).
            /// Stable and safe to edit by hand.
            [[nodiscard]] std::string to_text() const;
            /// Loads what `to_text` wrote, replacing every action it names. Returns how many lines were bad (they are skipped).
            usize from_text(std::string_view text);

            /// A prompt for the binding as the pad in hand prints it: "A", "Cross", "RT", "Stick Left", "Axis 3", "Hat 0 Up".
            [[nodiscard]] static std::string describe(const Control &control, Gamepads::DeviceKind kind);

          private:
            struct Runtime {
                bool down = false;
                bool was_down = false;
                f32 held = 0.0f;
                f32 value = 0.0f;
                glm::vec2 vector{0.0f};
                u32 device = 0;
            };

            [[nodiscard]] usize index_of(std::string_view name) const noexcept;

            std::vector<Action> actions_;
            std::vector<Runtime> runtime_;
            bool capturing_ = false;
            f32 capture_threshold_ = 0.6f;
            bool capture_baseline_set_ = false;
            std::unordered_map<u64, f32> capture_baseline_;
        };

        /// The devices of this tick: every mapped gamepad of `input`, plus (when `with_raw`) the raw state of every connected device
        /// and each touchpad's fingers.
        [[nodiscard]] std::vector<DeviceSnapshot> snapshot(const InputState &input, bool with_raw);

    } // namespace Actions

} // namespace SFT::Engine
