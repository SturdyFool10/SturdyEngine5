#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <array>
#include <expected>
#include <optional>
#include <string>
#include <vector>
#pragma endregion

#include <WindowManager/Gamepad.hpp>
#include <WindowManager/WindowError.hpp>

// Everything a modern controller can do beyond buttons and sticks, behind one API that does not care which pad, which
// platform or which input service (SDL, Steam Input, Windows GameInput) delivers it:
//
//   - what a pad *has* (`capabilities`), so a game can ask instead of guessing from a product id
//   - adaptive triggers (DualSense), with a fallback ladder for pads that lack them (see `TriggerOutcome`)
//   - touchpads (DualSense, Steam Deck / Steam Controller trackpads)
//   - lightbar, player lights, microphone light
//   - the button labels and glyph family of the pad in hand (A/B/X/Y, Cross/Circle/Square/Triangle, Nintendo's swapped pair)
//
// Rumble, trigger rumble, sensors, battery and raw joysticks stay in Gamepad.hpp.
//
// The trigger and lightbar encodings were written from the published community documentation of the DualSense output
// report; they have not been run against hardware in this tree.
namespace SFT::WindowManager::Gamepads {

    /// Who made the pad, as far as its buttons and glyphs go.
    enum class Family : u8 {
        Unknown,
        Xbox,
        PlayStation,
        Nintendo,
        Steam,
        /// A generic or unrecognized pad that follows the standard layout.
        Generic,
    };

    /// Which service delivers the pad's input.
    enum class Backend : u8 {
        /// SDL (every platform).
        Sdl,
        /// Read through SDL, with Steam Input's own output features (trigger effects, lights) layered on.
        SdlWithSteamInput,
        /// Windows GameInput, the engine's own backend (`GameInputBackend.hpp`): Xbox pads with impulse triggers, Guide and Share, background input.
        GameInput,
    };

    [[nodiscard]] Family family_of(DeviceKind kind) noexcept;

    /// How a trigger's output is being provided, best first. A game asks for a feel; the engine says how it got it.
    enum class TriggerOutcome : u8 {
        /// The pad's own adaptive trigger motor (DualSense).
        Native,
        /// The trigger's impulse motor (Xbox One family) vibrating to suggest the effect. No resistance.
        EmulatedImpulse,
        /// The body motors rumbling to suggest it.
        EmulatedBody,
        /// No output possible; `TriggerFeel` in the engine's input layer still reports the break points in software.
        SoftwareOnly,
    };

    enum class TriggerSide : u8 { Left, Right };

    /// What a trigger does. The set is the DualSense's, the superset of what other pads can do.
    enum class TriggerEffectKind : u8 {
        Off,
        /// Constant resistance from `position` to the end of the pull.
        Feedback,
        /// Resistance between `position` and `end_position`, then a click through, like a gun trigger.
        Weapon,
        /// Vibration from `position` to the end of the pull.
        Vibration,
        /// Resistance that builds between `position` and `end_position`, then snaps, like a bowstring.
        Bow,
        /// Two beats per period, like hooves.
        Galloping,
        /// A fast alternation between two strengths, like a machine gun or a motor.
        Machine,
        /// A resistance per tenth of the pull (`strengths`).
        MultiFeedback,
        /// Resistance that changes linearly from `start_strength` at `position` to `strength` at `end_position`.
        Slope,
        /// A vibration amplitude per tenth of the pull (`amplitudes`), all at `frequency`.
        MultiVibration,
    };

    /// A trigger feel. Positions are 0 (released) to 1 (fully pulled), strengths and amplitudes 0 to 1, frequencies in Hz,
    /// and are rounded to what the hardware can do (ten positions and eight strengths on a DualSense).
    struct TriggerEffect {
        TriggerEffectKind kind = TriggerEffectKind::Off;
        f32 position = 0.0f;
        f32 end_position = 1.0f;
        f32 strength = 1.0f;
        f32 start_strength = 0.0f;
        /// Bow: the strength of the snap. Machine: the second strength.
        f32 snap_strength = 1.0f;
        f32 amplitude = 1.0f;
        f32 frequency = 40.0f;
        /// Machine: the length of one cycle in seconds. Galloping: the length of one stride.
        f32 period = 0.05f;
        /// Galloping: where in the stride the two beats fall, 0..1 with `first_foot` < `second_foot`.
        f32 first_foot = 0.2f;
        f32 second_foot = 0.6f;
        std::array<f32, 10> strengths{};
        std::array<f32, 10> amplitudes{};

        [[nodiscard]] static TriggerEffect off() noexcept { return {}; }
        [[nodiscard]] static TriggerEffect feedback(f32 position, f32 strength) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::Feedback, .position = position, .strength = strength};
        }
        [[nodiscard]] static TriggerEffect weapon(f32 start, f32 end, f32 strength) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::Weapon, .position = start, .end_position = end, .strength = strength};
        }
        [[nodiscard]] static TriggerEffect vibration(f32 position, f32 amplitude, f32 frequency_hz) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::Vibration, .position = position, .amplitude = amplitude, .frequency = frequency_hz};
        }
        [[nodiscard]] static TriggerEffect bow(f32 start, f32 end, f32 strength, f32 snap) noexcept {
            return TriggerEffect{
                .kind = TriggerEffectKind::Bow, .position = start, .end_position = end, .strength = strength, .snap_strength = snap};
        }
        [[nodiscard]] static TriggerEffect galloping(f32 start, f32 end, f32 first_foot, f32 second_foot, f32 frequency_hz) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::Galloping,
                                 .position = start,
                                 .end_position = end,
                                 .frequency = frequency_hz,
                                 .first_foot = first_foot,
                                 .second_foot = second_foot};
        }
        [[nodiscard]] static TriggerEffect machine(f32 start, f32 end, f32 strength_a, f32 strength_b, f32 frequency_hz, f32 period) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::Machine,
                                 .position = start,
                                 .end_position = end,
                                 .strength = strength_a,
                                 .snap_strength = strength_b,
                                 .frequency = frequency_hz,
                                 .period = period};
        }
        [[nodiscard]] static TriggerEffect multi_feedback(const std::array<f32, 10> &strengths) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::MultiFeedback, .strengths = strengths};
        }
        [[nodiscard]] static TriggerEffect slope(f32 start, f32 end, f32 start_strength, f32 end_strength) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::Slope,
                                 .position = start,
                                 .end_position = end,
                                 .strength = end_strength,
                                 .start_strength = start_strength};
        }
        [[nodiscard]] static TriggerEffect multi_vibration(const std::array<f32, 10> &amplitudes, f32 frequency_hz) noexcept {
            return TriggerEffect{.kind = TriggerEffectKind::MultiVibration, .frequency = frequency_hz, .amplitudes = amplitudes};
        }
    };

    /// What a pad has. Everything is read from the device, not guessed from its name.
    struct Capabilities {
        Family family = Family::Unknown;
        DeviceKind kind = DeviceKind::Unknown;
        Backend backend = Backend::Sdl;

        /// Standard layout buttons the pad really has (bit `n` is `Button(n)`); Misc1 is Share / Mic / Capture, the paddles are
        /// Elite / Edge / Steam back grips.
        u32 buttons_present = 0;

        bool rumble = false;
        /// Motors in the triggers (Xbox One family).
        bool trigger_rumble = false;
        /// Resistance motors in the triggers (DualSense family).
        bool adaptive_triggers = false;
        /// A voice-coil or HD rumble actuator that can play waveforms (DualSense, Switch Pro). The engine plays it through rumble
        /// envelopes; raw waveform output is not exposed.
        bool hd_haptics = false;
        bool rgb_led = false;
        bool mono_led = false;
        bool player_led = false;
        u8 player_led_count = 0;
        /// A microphone light the pad drives (DualSense).
        bool mic_led = false;
        bool accelerometer = false;
        bool gyroscope = false;
        u8 touchpad_count = 0;
        u8 touchpad_fingers = 0;
        bool battery = false;
        bool wireless = false;
        u16 firmware = 0;
        /// Lights that can be colored separately (`LightingGroup` bits; GameInput pads and keyboards). A pad with one lightbar has bit 4 (center) set.
        u32 lighting_groups = 0;
        /// Motors `play_haptic` can play real waveforms on (GameInput pads); pads without them are driven through their rumble motors.
        u8 haptic_motors = 0;
    };

    /// One finger on a pad's touchpad. Positions are 0..1 across the pad, (0, 0) at the top left.
    struct TouchFinger {
        bool down = false;
        f32 x = 0.0f;
        f32 y = 0.0f;
        f32 pressure = 0.0f;
    };

    /// What a button is printed as on this pad, for on-screen prompts.
    enum class Label : u8 {
        Unknown,
        A,
        B,
        X,
        Y,
        Cross,
        Circle,
        Square,
        Triangle,
    };

    /// Where the pad got its mapping from.
    struct Mapping {
        /// The SDL mapping string (`guid,name,a:b0,...`); empty for a device with no gamepad mapping.
        std::string text;
        std::string guid;
    };

    /// The capabilities of a pad. Fails for a pad that is not connected.
    [[nodiscard]] std::expected<Capabilities, WindowError> capabilities(u32 id) noexcept;

    /// The fingers on touchpad `touchpad` (usually 0) of a pad that has one.
    [[nodiscard]] std::expected<std::vector<TouchFinger>, WindowError> touchpad(u32 id, u32 touchpad = 0) noexcept;

    /// What `button` is printed as on this pad (the pad's buttons are positional: `South` is the bottom face button, which a
    /// Nintendo pad prints as B and a PlayStation pad as Cross).
    [[nodiscard]] Label button_label(u32 id, Button button) noexcept;
    [[nodiscard]] Label button_label(DeviceKind kind, Button button) noexcept;
    /// "A", "Cross", "Share", "L1", "LB", ... suitable as text when there is no glyph art.
    [[nodiscard]] std::string button_name(DeviceKind kind, Button button);
    [[nodiscard]] std::string axis_name(DeviceKind kind, Axis axis);

    /// The sensor's sample rate in Hz, or 0 when unknown.
    [[nodiscard]] f32 sensor_rate(u32 id, SensorKind sensor) noexcept;

    /// The mapping a pad uses, and a way to give one a different one, which is how any layout is supported: a pad SDL does
    /// not know gets a mapping string from the game's own database, or from a user's rebind.
    [[nodiscard]] std::expected<Mapping, WindowError> mapping(u32 id) noexcept;
    [[nodiscard]] std::expected<void, WindowError> set_mapping(u32 id, const std::string &mapping_text) noexcept;
    /// Adds mappings (a whole `gamecontrollerdb.txt`, one per line) for devices connected now or later. Returns how many were new.
    [[nodiscard]] std::expected<u32, WindowError> add_mappings(const std::string &database_text) noexcept;

    /// Sets a trigger's feel. Succeeds with how it was done; a pad with no way to do anything returns `SoftwareOnly`, not an
    /// error, so a game can call this on whatever is plugged in. Only an unknown pad fails.
    [[nodiscard]] std::expected<TriggerOutcome, WindowError> set_trigger_effect(u32 id, TriggerSide side, const TriggerEffect &effect) noexcept;

    /// The effect last set on a trigger, if it is not off.
    [[nodiscard]] std::optional<TriggerEffect> active_trigger_effect(u32 id, TriggerSide side) noexcept;

    /// What a trigger effect feels like at one moment, for pads that cannot do it in hardware and for gameplay code that wants
    /// the break points whatever the pad.
    struct TriggerSample {
        /// 0..1: how hard the trigger pushes back at this pull (a DualSense does it; nothing else can, so it is only reported).
        f32 resistance = 0.0f;
        /// 0..1 and Hz: the vibration at this pull.
        f32 vibration = 0.0f;
        f32 vibration_hz = 0.0f;
        /// The pull is past the effect's break point (a weapon's click, a bow's release).
        bool past_break = false;
    };

    /// `pull` is 0..1, `time_s` seconds since the effect started (it drives the pulsing effects).
    [[nodiscard]] TriggerSample sample_trigger_effect(const TriggerEffect &effect, f32 pull, f32 time_s) noexcept;

    /// Drives the trigger motors and body rumble of pads that cannot do `set_trigger_effect` natively, from the effects set on them
    /// and the triggers' current pull. Call once per frame (the engine's input system does).
    void update_trigger_emulation(f32 delta_seconds) noexcept;

    /// The RGB lightbar and the player lights. `player_lights` is a bitmask (bit 0 the first light).
    [[nodiscard]] std::expected<void, WindowError> set_lightbar(u32 id, u8 red, u8 green, u8 blue) noexcept;
    [[nodiscard]] std::expected<void, WindowError> set_player_lights(u32 id, u8 player_lights) noexcept;
    /// The microphone-mute light (DualSense): 0 off, 1 on, 2 pulsing.
    [[nodiscard]] std::expected<void, WindowError> set_mic_light(u32 id, u8 mode) noexcept;

    /// The lights of a pad or keyboard that can be colored separately: `LightingGroup` bits (1 left stick, 2 right stick, 4 d-pad, 8 face buttons,
    /// 16 center light, 32 keyboard keys, 64 / 128 headset). A pad with a single lightbar reports 16.
    [[nodiscard]] std::expected<u32, WindowError> lighting_groups(u32 id) noexcept;
    /// Colors the lights in `groups`; a pad with one light takes the color whichever groups are named.
    [[nodiscard]] std::expected<void, WindowError> set_lighting(u32 id, u32 groups, u8 red, u8 green, u8 blue) noexcept;
    /// Gives the lights back to the system's own pattern (GameInput pads); a pad with a lightbar goes dark, since SDL has no "default".
    [[nodiscard]] std::expected<void, WindowError> reset_lighting(u32 id) noexcept;

    /// Where a haptic motor is.
    enum class HapticMotor : u8 { All, LeftGrip, RightGrip, LeftTrigger, RightTrigger };

    /// How a haptic pulse was played.
    enum class HapticOutcome : u8 {
        /// A real waveform on the motor's own channel (the motor can follow the frequency).
        Waveform,
        /// Mapped onto the pad's rumble motors (low frequencies to the heavy one, high to the light one); the frequency only steers the mix.
        Rumble,
    };

    /// Plays a pulse on a haptic motor: `amplitude` 0..1, `frequency_hz` the pitch, for `duration_ms`. Pads whose service lets the engine play
    /// waveforms on their motors (Xbox pads through GameInput) get the real thing; every other pad with rumble gets the closest thing its motors
    /// can do. Fails only for an unknown pad or one with no motors at all.
    [[nodiscard]] std::expected<HapticOutcome, WindowError> play_haptic(u32 id, HapticMotor motor, f32 amplitude, f32 frequency_hz, u32 duration_ms) noexcept;
    void stop_haptics(u32 id) noexcept;

    /// Sends a raw output report to the pad's driver (SDL's `SDL_SendGamepadEffect`): for a pad family the engine does not
    /// know. The data layout is the driver's.
    [[nodiscard]] std::expected<void, WindowError> send_raw_effect(u32 id, const void *data, usize size) noexcept;

    // -- Encoders, exposed so they can be tested and reused without a pad --

    /// The DualSense output-report block for one trigger: 11 bytes, the first the mode.
    [[nodiscard]] std::array<u8, 11> encode_dualsense_trigger(const TriggerEffect &effect) noexcept;

    /// The 47-byte effects state SDL's PS5 driver takes (`DS5EffectsState_t`).
    struct DualSenseEffects {
        std::array<u8, 47> bytes{};
        static constexpr usize size = 47;
        /// Marks which trigger blocks the report changes.
        void set_trigger(TriggerSide side, const std::array<u8, 11> &block) noexcept;
        /// Lightbar color and its enable bit.
        void set_lightbar(u8 red, u8 green, u8 blue) noexcept;
        void set_player_lights(u8 mask) noexcept;
        void set_mic_light(u8 mode) noexcept;
    };

} // namespace SFT::WindowManager::Gamepads
