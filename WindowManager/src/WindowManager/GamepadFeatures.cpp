#include <WindowManager/GamepadFeatures.hpp>

#include <WindowManager/GameInputBackend.hpp>
#include <WindowManager/GamepadInternal.hpp>
#include <WindowManager/SteamInput.hpp>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

using std::expected;
using std::unexpected;

namespace SFT::WindowManager::Gamepads {

    namespace {

        constexpr f32 kPi = 3.14159265358979f;

        [[nodiscard]] constexpr f32 clamp01(f32 v) noexcept {
            return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        }

        /// A 0..1 position as one of the ten trigger zones.
        [[nodiscard]] int zone_of(f32 position) noexcept {
            return std::clamp(static_cast<int>(std::lround(clamp01(position) * 9.0f)), 0, 9);
        }

        /// A 0..1 strength as the hardware's 0..8.
        [[nodiscard]] int strength8_of(f32 strength) noexcept {
            return std::clamp(static_cast<int>(std::lround(clamp01(strength) * 8.0f)), 0, 8);
        }

        [[nodiscard]] int byte_of(f32 value, f32 maximum) noexcept {
            return std::clamp(static_cast<int>(std::lround(value / maximum * 255.0f)), 0, 255);
        }

        struct PerPad {
            std::optional<TriggerEffect> effect[2];
            f32 pull_before[2] = {0.0f, 0.0f};
            f32 age[2] = {0.0f, 0.0f};
            f32 click_left[2] = {0.0f, 0.0f};
        };

        std::mutex g_effects_mutex;
        std::map<u32, PerPad> g_pads;

        [[nodiscard]] usize side_index(TriggerSide side) noexcept {
            return side == TriggerSide::Left ? 0u : 1u;
        }

        [[nodiscard]] expected<void, WindowError> sent(bool ok, const char *fallback) noexcept {
            return ok ? expected<void, WindowError>{} : unexpected(Detail::sdl_failure(WindowErrorCode::Unsupported, fallback));
        }

        void put_u16(std::array<u8, 11> &block, usize at, u32 value) noexcept {
            block[at] = static_cast<u8>(value & 0xff);
            block[at + 1] = static_cast<u8>((value >> 8) & 0xff);
        }

        /// Shared by the "per zone" effects: bit `i` of the active mask for each zone with a strength, and 3 bits per zone of
        /// `strength - 1`, packed into 32 bits, written at `at`.
        void put_zone_strengths(std::array<u8, 11> &block, const std::array<int, 10> &strengths) noexcept {
            u32 active = 0;
            u32 packed = 0;
            for (int zone = 0; zone < 10; ++zone) {
                if (strengths[static_cast<usize>(zone)] > 0) {
                    active |= 1u << zone;
                    packed |= static_cast<u32>((strengths[static_cast<usize>(zone)] - 1) & 7) << (3 * zone);
                }
            }
            put_u16(block, 1, active);
            put_u16(block, 3, packed & 0xffff);
            put_u16(block, 5, packed >> 16);
        }

        /// The fingerprint of the family of pads that has DualSense's adaptive triggers.
        [[nodiscard]] bool has_adaptive_triggers(DeviceKind kind) noexcept {
            return kind == DeviceKind::Ps5;
        }

        [[nodiscard]] DeviceKind kind_of_pad(SDL_Gamepad *pad) noexcept {
            switch (SDL_GetGamepadType(pad)) {
                case SDL_GAMEPAD_TYPE_STANDARD: return DeviceKind::Standard;
                case SDL_GAMEPAD_TYPE_XBOX360: return DeviceKind::Xbox360;
                case SDL_GAMEPAD_TYPE_XBOXONE: return DeviceKind::XboxOne;
                case SDL_GAMEPAD_TYPE_PS3: return DeviceKind::Ps3;
                case SDL_GAMEPAD_TYPE_PS4: return DeviceKind::Ps4;
                case SDL_GAMEPAD_TYPE_PS5: return DeviceKind::Ps5;
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return DeviceKind::SwitchPro;
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: return DeviceKind::JoyConLeft;
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: return DeviceKind::JoyConRight;
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return DeviceKind::JoyConPair;
                case SDL_GAMEPAD_TYPE_GAMECUBE: return DeviceKind::GameCube;
                case static_cast<SDL_GamepadType>(12): return DeviceKind::Steam;
                default: return DeviceKind::Unknown;
            }
        }

        /// Sends a DualSense effects block through SDL's PS5 driver.
        [[nodiscard]] expected<void, WindowError> send_dualsense(u32 id, const DualSenseEffects &effects) noexcept {
            const std::lock_guard lock{Detail::gamepad_mutex()};
            const auto pad = Detail::pad_locked(id);
            if (!pad) {
                return unexpected(pad.error());
            }
            if (kind_of_pad(*pad) != DeviceKind::Ps5) {
                return unexpected(WindowError{WindowErrorCode::Unsupported, "This is not a DualSense."});
            }
            return sent(SDL_SendGamepadEffect(*pad, effects.bytes.data(), static_cast<int>(effects.bytes.size())),
                        "SDL could not send the DualSense effect (is the pad open through the HID driver?).");
        }

        [[nodiscard]] Label face_label(Family family, Button button) noexcept {
            const bool ps = family == Family::PlayStation;
            const bool nintendo = family == Family::Nintendo;
            switch (button) {
                case Button::South: return ps ? Label::Cross : (nintendo ? Label::B : Label::A);
                case Button::East: return ps ? Label::Circle : (nintendo ? Label::A : Label::B);
                case Button::West: return ps ? Label::Square : (nintendo ? Label::Y : Label::X);
                case Button::North: return ps ? Label::Triangle : (nintendo ? Label::X : Label::Y);
                default: return Label::Unknown;
            }
        }

    } // namespace

    Family family_of(DeviceKind kind) noexcept {
        switch (kind) {
            case DeviceKind::Xbox360:
            case DeviceKind::XboxOne: return Family::Xbox;
            case DeviceKind::Ps3:
            case DeviceKind::Ps4:
            case DeviceKind::Ps5: return Family::PlayStation;
            case DeviceKind::SwitchPro:
            case DeviceKind::JoyConLeft:
            case DeviceKind::JoyConRight:
            case DeviceKind::JoyConPair:
            case DeviceKind::GameCube: return Family::Nintendo;
            case DeviceKind::Steam: return Family::Steam;
            case DeviceKind::Standard: return Family::Generic;
            default: return Family::Unknown;
        }
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // Encoders
    // ---------------------------------------------------------------------------------------------------------------------

    std::array<u8, 11> encode_dualsense_trigger(const TriggerEffect &effect) noexcept {
        std::array<u8, 11> block{};
        const int start = zone_of(effect.position);
        const int end = zone_of(effect.end_position);
        const int strength = strength8_of(effect.strength);
        switch (effect.kind) {
            case TriggerEffectKind::Off: break;
            case TriggerEffectKind::Feedback: {
                if (strength == 0) {
                    break;
                }
                std::array<int, 10> zones{};
                for (int zone = start; zone < 10; ++zone) {
                    zones[static_cast<usize>(zone)] = strength;
                }
                block[0] = 0x21;
                put_zone_strengths(block, zones);
                break;
            }
            case TriggerEffectKind::MultiFeedback: {
                std::array<int, 10> zones{};
                bool any = false;
                for (usize zone = 0; zone < 10; ++zone) {
                    zones[zone] = strength8_of(effect.strengths[zone]);
                    any = any || zones[zone] > 0;
                }
                if (!any) {
                    break;
                }
                block[0] = 0x21;
                put_zone_strengths(block, zones);
                break;
            }
            case TriggerEffectKind::Slope: {
                const int from = std::min(start, end);
                const int to = std::max(start, end);
                const f32 first = from == start ? effect.start_strength : effect.strength;
                const f32 last = from == start ? effect.strength : effect.start_strength;
                std::array<int, 10> zones{};
                bool any = false;
                for (int zone = from; zone <= to; ++zone) {
                    const f32 t = to > from ? static_cast<f32>(zone - from) / static_cast<f32>(to - from) : 1.0f;
                    zones[static_cast<usize>(zone)] = strength8_of(first + (last - first) * t);
                    any = any || zones[static_cast<usize>(zone)] > 0;
                }
                if (!any) {
                    break;
                }
                // A slope keeps resisting past its end at its last strength.
                for (int zone = to + 1; zone < 10; ++zone) {
                    zones[static_cast<usize>(zone)] = zones[static_cast<usize>(to)];
                }
                block[0] = 0x21;
                put_zone_strengths(block, zones);
                break;
            }
            case TriggerEffectKind::Weapon: {
                if (strength == 0) {
                    break;
                }
                const int a = std::clamp(start, 2, 7);
                const int b = std::clamp(end, a + 1, 8);
                block[0] = 0x25;
                put_u16(block, 1, (1u << a) | (1u << b));
                block[3] = static_cast<u8>(strength - 1);
                break;
            }
            case TriggerEffectKind::Bow: {
                if (strength == 0 || strength8_of(effect.snap_strength) == 0) {
                    break;
                }
                const int a = std::clamp(start, 0, 8);
                const int b = std::clamp(end, a + 1, 8);
                const u32 pair = static_cast<u32>((strength - 1) & 7) | (static_cast<u32>((strength8_of(effect.snap_strength) - 1) & 7) << 3);
                block[0] = 0x22;
                put_u16(block, 1, (1u << a) | (1u << b));
                put_u16(block, 3, pair);
                break;
            }
            case TriggerEffectKind::Galloping: {
                const int a = std::clamp(start, 0, 8);
                const int b = std::clamp(end, a + 1, 9);
                const int first = std::clamp(static_cast<int>(std::lround(clamp01(effect.first_foot) * 6.0f)), 0, 6);
                const int second = std::clamp(static_cast<int>(std::lround(clamp01(effect.second_foot) * 7.0f)), first + 1, 7);
                block[0] = 0x23;
                put_u16(block, 1, (1u << a) | (1u << b));
                block[3] = static_cast<u8>(((second & 7) << 3) | (first & 7));
                block[4] = static_cast<u8>(byte_of(effect.frequency, 255.0f));
                break;
            }
            case TriggerEffectKind::Machine: {
                const int a = std::clamp(start, 0, 8);
                const int b = std::clamp(end, a, 9);
                const int one = std::clamp(static_cast<int>(std::lround(clamp01(effect.strength) * 7.0f)), 0, 7);
                const int two = std::clamp(static_cast<int>(std::lround(clamp01(effect.snap_strength) * 7.0f)), 0, 7);
                block[0] = 0x27;
                put_u16(block, 1, (1u << a) | (1u << b));
                block[3] = static_cast<u8>(((two & 7) << 3) | (one & 7));
                block[4] = static_cast<u8>(byte_of(effect.frequency, 255.0f));
                // The period is in ticks of 1/100 s on the wire.
                block[5] = static_cast<u8>(std::clamp(static_cast<int>(std::lround(effect.period * 100.0f)), 0, 255));
                break;
            }
            case TriggerEffectKind::Vibration: {
                const int amplitude = strength8_of(effect.amplitude);
                if (amplitude == 0 || effect.frequency <= 0.0f) {
                    break;
                }
                std::array<int, 10> zones{};
                for (int zone = start; zone < 10; ++zone) {
                    zones[static_cast<usize>(zone)] = amplitude;
                }
                block[0] = 0x26;
                put_zone_strengths(block, zones);
                block[9] = static_cast<u8>(byte_of(effect.frequency, 255.0f));
                break;
            }
            case TriggerEffectKind::MultiVibration: {
                std::array<int, 10> zones{};
                bool any = false;
                for (usize zone = 0; zone < 10; ++zone) {
                    zones[zone] = strength8_of(effect.amplitudes[zone]);
                    any = any || zones[zone] > 0;
                }
                if (!any || effect.frequency <= 0.0f) {
                    break;
                }
                block[0] = 0x26;
                put_zone_strengths(block, zones);
                block[9] = static_cast<u8>(byte_of(effect.frequency, 255.0f));
                break;
            }
        }
        if (block[0] == 0x00) {
            block[0] = 0x05; // "off": the mode the report uses to release the trigger
        }
        return block;
    }

    void DualSenseEffects::set_trigger(TriggerSide side, const std::array<u8, 11> &block) noexcept {
        const bool right = side == TriggerSide::Right;
        bytes[0] |= right ? 0x04 : 0x08;
        std::copy(block.begin(), block.end(), bytes.begin() + (right ? 10 : 21));
    }

    void DualSenseEffects::set_lightbar(u8 red, u8 green, u8 blue) noexcept {
        bytes[1] |= 0x04;
        bytes[44] = red;
        bytes[45] = green;
        bytes[46] = blue;
    }

    void DualSenseEffects::set_player_lights(u8 mask) noexcept {
        bytes[1] |= 0x10;
        bytes[43] = static_cast<u8>(mask & 0x1f);
    }

    void DualSenseEffects::set_mic_light(u8 mode) noexcept {
        bytes[1] |= 0x01;
        bytes[8] = mode;
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // Labels
    // ---------------------------------------------------------------------------------------------------------------------

    Label button_label(DeviceKind kind, Button button) noexcept {
        return face_label(family_of(kind), button);
    }

    Label button_label(u32 id, Button button) noexcept {
        if (GameInputBackend::owns(id)) {
            const auto device = GameInputBackend::device(id);
            return device ? face_label(family_of(device->kind), button) : Label::Unknown;
        }
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto pad = Detail::pad_locked(id);
        return pad ? face_label(family_of(kind_of_pad(*pad)), button) : Label::Unknown;
    }

    std::string button_name(DeviceKind kind, Button button) {
        const Family family = family_of(kind);
        const bool ps = family == Family::PlayStation;
        const bool nintendo = family == Family::Nintendo;
        switch (face_label(family, button)) {
            case Label::A: return "A";
            case Label::B: return "B";
            case Label::X: return "X";
            case Label::Y: return "Y";
            case Label::Cross: return "Cross";
            case Label::Circle: return "Circle";
            case Label::Square: return "Square";
            case Label::Triangle: return "Triangle";
            case Label::Unknown: break;
        }
        switch (button) {
            case Button::Back:
                return ps ? (kind == DeviceKind::Ps5 ? "Create" : (kind == DeviceKind::Ps4 ? "Share" : "Select"))
                          : (nintendo ? "-" : (kind == DeviceKind::Xbox360 ? "Back" : "View"));
            case Button::Start: return ps ? (kind == DeviceKind::Ps3 ? "Start" : "Options") : (nintendo ? "+" : "Menu");
            case Button::Guide: return ps ? "PS" : (nintendo ? "Home" : (family == Family::Steam ? "Steam" : "Xbox"));
            case Button::LeftStick: return ps ? "L3" : "LS";
            case Button::RightStick: return ps ? "R3" : "RS";
            case Button::LeftShoulder: return ps ? "L1" : (nintendo ? "L" : "LB");
            case Button::RightShoulder: return ps ? "R1" : (nintendo ? "R" : "RB");
            case Button::DpadUp: return "D-Pad Up";
            case Button::DpadDown: return "D-Pad Down";
            case Button::DpadLeft: return "D-Pad Left";
            case Button::DpadRight: return "D-Pad Right";
            case Button::Misc1: return ps ? "Mute" : (nintendo ? "Capture" : (family == Family::Steam ? "Quick Access" : "Share"));
            case Button::Touchpad: return "Touchpad";
            case Button::RightPaddle1: return family == Family::Steam ? "R4" : (ps ? "Right Function" : "P1");
            case Button::LeftPaddle1: return family == Family::Steam ? "L4" : (ps ? "Left Function" : "P3");
            case Button::RightPaddle2: return family == Family::Steam ? "R5" : "P2";
            case Button::LeftPaddle2: return family == Family::Steam ? "L5" : "P4";
            default: break;
        }
        return "Button " + std::to_string(static_cast<int>(button));
    }

    std::string axis_name(DeviceKind kind, Axis axis) {
        const Family family = family_of(kind);
        switch (axis) {
            case Axis::LeftX: return "Left Stick X";
            case Axis::LeftY: return "Left Stick Y";
            case Axis::RightX: return "Right Stick X";
            case Axis::RightY: return "Right Stick Y";
            case Axis::LeftTrigger: return family == Family::PlayStation ? "L2" : (family == Family::Nintendo ? "ZL" : "LT");
            case Axis::RightTrigger: return family == Family::PlayStation ? "R2" : (family == Family::Nintendo ? "ZR" : "RT");
            default: break;
        }
        return "Axis";
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // Device queries
    // ---------------------------------------------------------------------------------------------------------------------

    expected<Capabilities, WindowError> capabilities(u32 id) noexcept {
        if (GameInputBackend::owns(id)) {
            const auto device = GameInputBackend::device(id);
            if (!device) {
                return unexpected(WindowError{WindowErrorCode::InvalidArgument, "No such gamepad is connected."});
            }
            Capabilities out;
            out.kind = device->kind;
            out.family = family_of(out.kind);
            out.backend = Backend::GameInput;
            // The standard layout's buttons an Xbox pad has: the face buttons, view / menu, sticks, shoulders and the d-pad, with Guide and Share
            // when the service reports them.
            for (const Button button : {Button::South, Button::East, Button::West, Button::North, Button::Back, Button::Start, Button::LeftStick,
                                        Button::RightStick, Button::LeftShoulder, Button::RightShoulder, Button::DpadUp, Button::DpadDown,
                                        Button::DpadLeft, Button::DpadRight}) {
                out.buttons_present |= 1u << static_cast<u32>(button);
            }
            if (device->guide_button) {
                out.buttons_present |= 1u << static_cast<u32>(Button::Guide);
            }
            if (device->share_button) {
                out.buttons_present |= 1u << static_cast<u32>(Button::Misc1);
            }
            out.rumble = device->rumble;
            out.trigger_rumble = device->trigger_rumble;
            out.accelerometer = device->accelerometer;
            out.gyroscope = device->gyroscope;
            out.lighting_groups = device->lighting_groups;
            out.rgb_led = device->lighting_groups != 0;
            out.haptic_motors = static_cast<u8>(std::min<u32>(device->haptic_motors, 255));
            out.hd_haptics = device->haptic_motors > 0;
            // The touch surfaces that are pads (a touchscreen is not a pad's touchpad).
            for (const GameInputBackend::TouchSurfaceInfo &surface : GameInputBackend::touch_surfaces(id)) {
                if (surface.surface != TouchSurface::Touchscreen) {
                    ++out.touchpad_count;
                    out.touchpad_fingers = static_cast<u8>(std::max<u32>(out.touchpad_fingers, std::min<u32>(surface.max_contacts, 255)));
                }
            }
            if (const auto battery = GameInputBackend::battery(id)) {
                out.battery = true;
            }
            return out;
        }
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto found = Detail::pad_locked(id);
        if (!found) {
            return unexpected(found.error());
        }
        SDL_Gamepad *pad = *found;
        Capabilities out;
        out.kind = kind_of_pad(pad);
        out.family = family_of(out.kind);
        for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
            if (SDL_GamepadHasButton(pad, static_cast<SDL_GamepadButton>(button))) {
                out.buttons_present |= 1u << button;
            }
        }
        const SDL_PropertiesID properties = SDL_GetGamepadProperties(pad);
        out.rumble = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
        out.trigger_rumble = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false);
        out.rgb_led = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
        out.mono_led = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_MONO_LED_BOOLEAN, false);
        out.player_led = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_PLAYER_LED_BOOLEAN, false);
        out.lighting_groups = out.rgb_led ? 0x10u : 0u; // one lightbar is the center light
        out.adaptive_triggers = has_adaptive_triggers(out.kind);
        out.hd_haptics = out.kind == DeviceKind::Ps5 || out.kind == DeviceKind::SwitchPro || out.kind == DeviceKind::JoyConPair ||
                         out.kind == DeviceKind::JoyConLeft || out.kind == DeviceKind::JoyConRight;
        out.mic_led = out.kind == DeviceKind::Ps5;
        out.player_led_count = out.kind == DeviceKind::Ps5 ? 5 : (out.family == Family::Nintendo && out.kind != DeviceKind::GameCube ? 4 : 0);
        out.player_led = out.player_led || out.player_led_count > 0;
        out.accelerometer = SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL);
        out.gyroscope = SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO);
        const int pads = SDL_GetNumGamepadTouchpads(pad);
        out.touchpad_count = static_cast<u8>(std::clamp(pads, 0, 255));
        out.touchpad_fingers = pads > 0 ? static_cast<u8>(std::clamp(SDL_GetNumGamepadTouchpadFingers(pad, 0), 0, 255)) : 0;
        int percent = -1;
        const SDL_PowerState power = SDL_GetGamepadPowerInfo(pad, &percent);
        out.battery = power == SDL_POWERSTATE_ON_BATTERY || power == SDL_POWERSTATE_CHARGING || power == SDL_POWERSTATE_CHARGED;
        out.wireless = SDL_GetGamepadConnectionState(pad) == SDL_JOYSTICK_CONNECTION_WIRELESS;
        out.firmware = SDL_GetGamepadFirmwareVersion(pad);
        // (Not `SteamInput::handle_for_gamepad`: that takes the same lock this function already holds.)
        out.backend = SteamInput::available() && SDL_GetGamepadSteamHandle(pad) != 0 ? Backend::SdlWithSteamInput : Backend::Sdl;
        return out;
    }

    expected<std::vector<TouchFinger>, WindowError> touchpad(u32 id, u32 touchpad_index) noexcept {
        if (GameInputBackend::owns(id)) {
            // The pad's own touch surfaces, counted among the ones that are pads.
            u32 seen = 0;
            for (const GameInputBackend::TouchSurfaceInfo &surface : GameInputBackend::touch_surfaces(id)) {
                if (surface.surface == TouchSurface::Touchscreen) {
                    continue;
                }
                if (seen++ != touchpad_index) {
                    continue;
                }
                try {
                    std::vector<TouchFinger> out;
                    for (const GameInputBackend::TouchContact &contact : GameInputBackend::touch_contacts(id, surface.index)) {
                        out.push_back(TouchFinger{true, contact.x, contact.y, 1.0f});
                    }
                    return out;
                } catch (...) {
                    return unexpected(WindowError{WindowErrorCode::OutOfMemory, "Out of memory reading the touchpad."});
                }
            }
            return unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no such touchpad."});
        }
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto found = Detail::pad_locked(id);
        if (!found) {
            return unexpected(found.error());
        }
        SDL_Gamepad *pad = *found;
        if (static_cast<int>(touchpad_index) >= SDL_GetNumGamepadTouchpads(pad)) {
            return unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no such touchpad."});
        }
        try {
            std::vector<TouchFinger> out;
            const int fingers = SDL_GetNumGamepadTouchpadFingers(pad, static_cast<int>(touchpad_index));
            for (int finger = 0; finger < fingers; ++finger) {
                TouchFinger value;
                bool down = false;
                if (SDL_GetGamepadTouchpadFinger(pad, static_cast<int>(touchpad_index), finger, &down, &value.x, &value.y, &value.pressure)) {
                    value.down = down;
                }
                out.push_back(value);
            }
            return out;
        } catch (...) {
            return unexpected(WindowError{WindowErrorCode::OutOfMemory, "Out of memory reading the touchpad."});
        }
    }

    f32 sensor_rate(u32 id, SensorKind sensor) noexcept {
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto found = Detail::pad_locked(id);
        return found ? SDL_GetGamepadSensorDataRate(*found, sensor == SensorKind::Accelerometer ? SDL_SENSOR_ACCEL : SDL_SENSOR_GYRO) : 0.0f;
    }

    expected<Mapping, WindowError> mapping(u32 id) noexcept {
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto found = Detail::pad_locked(id);
        if (!found) {
            return unexpected(found.error());
        }
        try {
            Mapping out;
            if (char *text = SDL_GetGamepadMapping(*found)) {
                out.text = text;
                SDL_free(text);
            }
            char guid[64] = {};
            SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof(guid));
            out.guid = guid;
            return out;
        } catch (...) {
            return unexpected(WindowError{WindowErrorCode::OutOfMemory, "Out of memory reading the mapping."});
        }
    }

    expected<void, WindowError> set_mapping(u32 id, const std::string &mapping_text) noexcept {
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto found = Detail::pad_locked(id);
        if (!found) {
            return unexpected(found.error());
        }
        return sent(SDL_SetGamepadMapping(id, mapping_text.empty() ? nullptr : mapping_text.c_str()), "SDL rejected the mapping.");
    }

    expected<u32, WindowError> add_mappings(const std::string &database_text) noexcept {
        if (const auto started = list(); !started) {
            return unexpected(started.error());
        }
        const std::lock_guard lock{Detail::gamepad_mutex()};
        SDL_IOStream *stream = SDL_IOFromConstMem(database_text.data(), database_text.size());
        if (stream == nullptr) {
            return unexpected(Detail::sdl_failure(WindowErrorCode::OperationFailed, "Could not read the mapping database."));
        }
        const int added = SDL_AddGamepadMappingsFromIO(stream, true);
        if (added < 0) {
            return unexpected(Detail::sdl_failure(WindowErrorCode::OperationFailed, "SDL rejected the mapping database."));
        }
        return static_cast<u32>(added);
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // Output
    // ---------------------------------------------------------------------------------------------------------------------

    std::optional<TriggerEffect> active_trigger_effect(u32 id, TriggerSide side) noexcept {
        const std::lock_guard lock{g_effects_mutex};
        const auto found = g_pads.find(id);
        return found == g_pads.end() ? std::nullopt : found->second.effect[side_index(side)];
    }

    expected<TriggerOutcome, WindowError> set_trigger_effect(u32 id, TriggerSide side, const TriggerEffect &effect) noexcept {
        const auto caps = capabilities(id);
        if (!caps) {
            return unexpected(caps.error());
        }
        try {
            const std::lock_guard lock{g_effects_mutex};
            PerPad &state = g_pads[id];
            state.effect[side_index(side)] = effect.kind == TriggerEffectKind::Off ? std::nullopt : std::optional<TriggerEffect>{effect};
            state.age[side_index(side)] = 0.0f;
        } catch (...) {
            return unexpected(WindowError{WindowErrorCode::OutOfMemory, "Out of memory storing the trigger effect."});
        }
        // Steam owns the pad: it speaks to the hardware itself.
        if (SteamInput::route_trigger_effect(id, side, effect)) {
            return TriggerOutcome::Native;
        }
        if (caps->adaptive_triggers) {
            DualSenseEffects report;
            report.set_trigger(side, encode_dualsense_trigger(effect));
            if (send_dualsense(id, report)) {
                return TriggerOutcome::Native;
            }
        }
        // Everything else is finished each frame by `update_trigger_emulation` from the pull of the trigger.
        if (caps->trigger_rumble) {
            return TriggerOutcome::EmulatedImpulse;
        }
        return caps->rumble ? TriggerOutcome::EmulatedBody : TriggerOutcome::SoftwareOnly;
    }

    expected<u32, WindowError> lighting_groups(u32 id) noexcept {
        const auto caps = capabilities(id);
        if (!caps) {
            return unexpected(caps.error());
        }
        // A pad with one lightbar has the center light.
        return caps->lighting_groups != 0 ? caps->lighting_groups : (caps->rgb_led ? 0x10u : 0u);
    }

    expected<void, WindowError> set_lighting(u32 id, u32 groups, u8 red, u8 green, u8 blue) noexcept {
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::set_lighting(id, groups, red, green, blue)
                       ? expected<void, WindowError>{}
                       : unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no such lights."});
        }
        return set_lightbar(id, red, green, blue);
    }

    expected<void, WindowError> reset_lighting(u32 id) noexcept {
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::reset_lighting(id) ? expected<void, WindowError>{}
                                                        : unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no lights."});
        }
        return set_lightbar(id, 0, 0, 0);
    }

    expected<HapticOutcome, WindowError> play_haptic(u32 id, HapticMotor motor, f32 amplitude, f32 frequency_hz, u32 duration_ms) noexcept {
        const auto caps = capabilities(id);
        if (!caps) {
            return unexpected(caps.error());
        }
        amplitude = clamp01(amplitude);
        // Real waveforms on the pad's own motors, where the service lets us.
        if (GameInputBackend::owns(id) && caps->haptic_motors > 0) {
            using Location = GameInputBackend::HapticLocation;
            const auto locations = GameInputBackend::haptic_locations(id);
            bool played = false;
            for (const Location location : locations) {
                const bool wanted = motor == HapticMotor::All || (motor == HapticMotor::LeftGrip && location == Location::LeftGrip) ||
                                    (motor == HapticMotor::RightGrip && location == Location::RightGrip) ||
                                    (motor == HapticMotor::LeftTrigger && location == Location::LeftTrigger) ||
                                    (motor == HapticMotor::RightTrigger && location == Location::RightTrigger);
                if (wanted && location != Location::Unknown) {
                    played = GameInputBackend::play_haptic(id, location, amplitude, frequency_hz, duration_ms) || played;
                }
            }
            if (played) {
                return HapticOutcome::Waveform;
            }
        }
        // Everything else: the rumble motors. Low pitches go to the heavy motor and high ones to the light motor, so a deep thump and a buzz differ.
        const f32 low = amplitude * std::clamp(1.3f - frequency_hz / 200.0f, 0.3f, 1.0f);
        const f32 high = amplitude * std::clamp(frequency_hz / 150.0f, 0.3f, 1.0f);
        expected<void, WindowError> sent = unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no motors."});
        switch (motor) {
            case HapticMotor::All: sent = rumble(id, low, high, duration_ms); break;
            case HapticMotor::LeftGrip: sent = rumble(id, low, 0.0f, duration_ms); break;
            case HapticMotor::RightGrip: sent = rumble(id, 0.0f, high, duration_ms); break;
            case HapticMotor::LeftTrigger: sent = rumble_triggers(id, amplitude, 0.0f, duration_ms); break;
            case HapticMotor::RightTrigger: sent = rumble_triggers(id, 0.0f, amplitude, duration_ms); break;
        }
        if (!sent) {
            return unexpected(sent.error());
        }
        return HapticOutcome::Rumble;
    }

    void stop_haptics(u32 id) noexcept {
        if (GameInputBackend::owns(id)) {
            GameInputBackend::stop_haptics(id);
        }
        (void)rumble(id, 0.0f, 0.0f, 1);
        (void)rumble_triggers(id, 0.0f, 0.0f, 1);
    }

    expected<void, WindowError> set_lightbar(u32 id, u8 red, u8 green, u8 blue) noexcept {
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::set_lighting(id, GameInputBackend::LightAll, red, green, blue)
                       ? expected<void, WindowError>{}
                       : unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no light."});
        }
        if (SteamInput::route_led(id, red, green, blue)) {
            return {};
        }
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto pad = Detail::pad_locked(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        return sent(SDL_SetGamepadLED(*pad, red, green, blue), "This gamepad has no light.");
    }

    expected<void, WindowError> set_player_lights(u32 id, u8 player_lights) noexcept {
        if (const auto caps = capabilities(id); caps && caps->kind == DeviceKind::Ps5) {
            DualSenseEffects report;
            report.set_player_lights(player_lights);
            return send_dualsense(id, report);
        }
        // Other pads show one light for the player number.
        i32 index = -1;
        for (i32 bit = 0; bit < 8; ++bit) {
            if ((player_lights >> bit) & 1) {
                index = bit;
                break;
            }
        }
        return set_player_index(id, index);
    }

    expected<void, WindowError> set_mic_light(u32 id, u8 mode) noexcept {
        DualSenseEffects report;
        report.set_mic_light(mode);
        return send_dualsense(id, report);
    }

    expected<void, WindowError> send_raw_effect(u32 id, const void *data, usize size) noexcept {
        const std::lock_guard lock{Detail::gamepad_mutex()};
        const auto pad = Detail::pad_locked(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        return sent(SDL_SendGamepadEffect(*pad, data, static_cast<int>(size)), "This gamepad's driver does not take raw effects.");
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // Software trigger feel
    // ---------------------------------------------------------------------------------------------------------------------

    TriggerSample sample_trigger_effect(const TriggerEffect &effect, f32 pull, f32 time_s) noexcept {
        TriggerSample out;
        pull = clamp01(pull);
        const f32 start = clamp01(std::min(effect.position, effect.end_position));
        const f32 end = clamp01(std::max(effect.position, effect.end_position));
        const f32 strength = clamp01(effect.strength);
        const int zone = zone_of(pull);
        // 0..1 within a stride or cycle.
        const auto phase = [&](f32 period) { return period > 1.0e-4f ? std::fmod(time_s, period) / period : 0.0f; };
        switch (effect.kind) {
            case TriggerEffectKind::Off: break;
            case TriggerEffectKind::Feedback:
                out.resistance = pull >= effect.position ? strength : 0.0f;
                break;
            case TriggerEffectKind::Weapon:
                out.resistance = pull >= start && pull < end ? strength : 0.0f;
                out.past_break = pull >= end;
                break;
            case TriggerEffectKind::Vibration:
                if (pull >= effect.position) {
                    out.vibration = clamp01(effect.amplitude);
                    out.vibration_hz = effect.frequency;
                }
                break;
            case TriggerEffectKind::Bow:
                if (pull >= start && pull < end) {
                    out.resistance = strength * (end > start ? (pull - start) / (end - start) : 1.0f);
                }
                out.past_break = pull >= end;
                break;
            case TriggerEffectKind::Galloping:
                if (pull >= start && pull <= end) {
                    const f32 p = phase(effect.frequency > 0.0f ? 1.0f / effect.frequency : 0.1f);
                    const bool beat = std::fabs(p - effect.first_foot) < 0.08f || std::fabs(p - effect.second_foot) < 0.08f;
                    out.vibration = beat ? 1.0f : 0.0f;
                    out.vibration_hz = effect.frequency;
                }
                break;
            case TriggerEffectKind::Machine:
                if (pull >= start && pull <= end) {
                    const f32 p = phase(effect.period);
                    out.vibration = p < 0.5f ? clamp01(effect.strength) : clamp01(effect.snap_strength);
                    out.vibration_hz = effect.frequency;
                }
                break;
            case TriggerEffectKind::MultiFeedback:
                out.resistance = clamp01(effect.strengths[static_cast<usize>(zone)]);
                break;
            case TriggerEffectKind::Slope: {
                if (pull >= start) {
                    const f32 t = end > start ? clamp01((pull - start) / (end - start)) : 1.0f;
                    out.resistance = clamp01(effect.start_strength + (strength - effect.start_strength) * t);
                }
                break;
            }
            case TriggerEffectKind::MultiVibration:
                out.vibration = clamp01(effect.amplitudes[static_cast<usize>(zone)]);
                out.vibration_hz = effect.frequency;
                break;
        }
        return out;
    }

    void update_trigger_emulation(f32 delta_seconds) noexcept {
        struct Job {
            u32 id;
            std::optional<TriggerEffect> effect[2];
            f32 age[2];
            f32 pull_before[2];
            f32 click_left[2];
        };
        std::vector<Job> jobs;
        try {
            const std::lock_guard lock{g_effects_mutex};
            for (auto &[id, state] : g_pads) {
                if (state.effect[0] || state.effect[1]) {
                    jobs.push_back(Job{id,
                                       {state.effect[0], state.effect[1]},
                                       {state.age[0], state.age[1]},
                                       {state.pull_before[0], state.pull_before[1]},
                                       {state.click_left[0], state.click_left[1]}});
                }
            }
        } catch (...) {
            return;
        }
        for (Job &job : jobs) {
            const auto caps = capabilities(job.id);
            if (!caps || caps->adaptive_triggers) {
                continue; // the pad does it itself
            }
            const auto pad_state = state(job.id);
            if (!pad_state) {
                continue;
            }
            f32 motor[2] = {0.0f, 0.0f};
            f32 body_high = 0.0f;
            f32 body_low = 0.0f;
            f32 pulls[2] = {pad_state->axis(Axis::LeftTrigger), pad_state->axis(Axis::RightTrigger)};
            for (usize side = 0; side < 2; ++side) {
                if (!job.effect[side]) {
                    continue;
                }
                job.age[side] += delta_seconds;
                const TriggerSample sample = sample_trigger_effect(*job.effect[side], pulls[side], job.age[side]);
                // A pulse train at the effect's frequency, squared off; resistance, which no motor can push back with, is suggested by
                // a soft steady buzz that grows with it.
                const f32 wave = sample.vibration_hz > 0.0f && std::sin(2.0f * kPi * sample.vibration_hz * job.age[side]) < 0.0f ? 0.0f : 1.0f;
                f32 level = sample.vibration * wave + sample.resistance * 0.25f;
                // The break point is a short firm click, on the frame the pull goes through it.
                if (sample.past_break && !sample_trigger_effect(*job.effect[side], job.pull_before[side], job.age[side]).past_break) {
                    job.click_left[side] = 0.06f;
                }
                if (job.click_left[side] > 0.0f) {
                    level = 1.0f;
                    job.click_left[side] -= delta_seconds;
                }
                level = clamp01(level);
                if (caps->trigger_rumble) {
                    motor[side] = level;
                } else {
                    body_low = std::max(body_low, level * 0.5f);
                    body_high = std::max(body_high, level);
                }
            }
            {
                const std::lock_guard lock{g_effects_mutex};
                if (const auto found = g_pads.find(job.id); found != g_pads.end()) {
                    for (usize side = 0; side < 2; ++side) {
                        found->second.age[side] = job.age[side];
                        found->second.pull_before[side] = pulls[side];
                        found->second.click_left[side] = job.click_left[side];
                    }
                }
            }
            // A short duration so the motors stop by themselves if the game stops calling.
            if (caps->trigger_rumble) {
                (void)rumble_triggers(job.id, motor[0], motor[1], 80);
            } else if (caps->rumble && (body_low > 0.0f || body_high > 0.0f)) {
                (void)rumble(job.id, body_low, body_high, 80);
            }
        }
    }

} // namespace SFT::WindowManager::Gamepads
