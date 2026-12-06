#include <WindowManager/Gamepad.hpp>

#include <SDL3/SDL.h>

#include <WindowManager/GameInputBackend.hpp>
#include <WindowManager/SdlLog.hpp>
#include <WindowManager/SteamInput.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <set>

using std::expected;
using std::unexpected;

namespace SFT::WindowManager::Gamepads {

    namespace {

        static_assert(static_cast<int>(Button::Count) == SDL_GAMEPAD_BUTTON_COUNT, "the button list must mirror SDL's");
        static_assert(static_cast<int>(Axis::Count) == SDL_GAMEPAD_AXIS_COUNT, "the axis list must mirror SDL's");

        std::mutex g_mutex;
        std::map<u32, SDL_Gamepad *> g_gamepads;
        std::map<u32, SDL_Joystick *> g_joysticks;
        std::set<u32> g_known;
        std::vector<Event> g_events;
        bool g_started = false;

        [[nodiscard]] WindowError failure(WindowErrorCode code, const char *fallback) noexcept {
            const char *message = SDL_GetError();
            return WindowError{code, message != nullptr && message[0] != '\0' ? message : fallback};
        }

        [[nodiscard]] bool ensure_started() noexcept {
            if (g_started) {
                return true;
            }
            // A game keeps reading its pads while another window has focus.
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
            // The extended output reports (adaptive triggers, lightbar) of PlayStation pads, over USB and Bluetooth alike; some
            // platforms leave these off by default.
            SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
            SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_PLAYER_LED, "1");
            SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
            SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_JOY_CONS, "1");
            SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "auto");
            SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1");
            // Windows GameInput is how the system itself sees Xbox pads (impulse triggers, the Share button, background input). The engine's own
            // GameInput backend serves them (GameInputBackend.hpp); when it is running, SDL's XInput, Windows.Gaming.Input and GameInput drivers
            // are turned off so one pad is not listed twice. Without it (no header in the build, no service) SDL carries on as usual.
            if (GameInputBackend::start()) {
#if defined(SDL_HINT_JOYSTICK_GAMEINPUT)
                SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");
#endif
                SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
                SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
            }
            // Fully qualified: inside this namespace `Detail` is Gamepads::Detail, not the WindowManager one that holds the SDL log routing.
            ::SFT::WindowManager::Detail::route_sdl_logging_to_foundation();
            if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
                return false;
            }
            g_started = true;
            return true;
        }

        /// Refreshes the devices, opens new ones, closes vanished ones, and queues the connect/disconnect events. The
        /// lock is held by the caller.
        void refresh_locked() noexcept {
            SDL_UpdateJoysticks();
            SDL_UpdateGamepads();
            std::set<u32> present;
            int count = 0;
            if (SDL_JoystickID *ids = SDL_GetJoysticks(&count)) {
                // A pad GameInput serves is GameInput's: SDL's listing of the same pad (another driver of the same hardware) is left out. Pads are
                // matched by vendor and product, as many as GameInput has of each.
                std::map<std::pair<u16, u16>, int> served;
                for (const GameInputBackend::Device &device : GameInputBackend::devices()) {
                    ++served[{device.vendor, device.product}];
                }
                for (int i = 0; i < count; ++i) {
                    if (!served.empty()) {
                        const auto found = served.find({SDL_GetJoystickVendorForID(ids[i]), SDL_GetJoystickProductForID(ids[i])});
                        if (found != served.end() && found->second > 0) {
                            --found->second;
                            continue;
                        }
                    }
                    present.insert(ids[i]);
                }
                SDL_free(ids);
            }
            for (const u32 id : present) {
                if (g_known.insert(id).second) {
                    g_events.push_back(Event{EventKind::Connected, id});
                }
                if (SDL_IsGamepad(id)) {
                    if (!g_gamepads.contains(id)) {
                        if (SDL_Gamepad *pad = SDL_OpenGamepad(id)) {
                            g_gamepads.emplace(id, pad);
                        }
                    }
                } else if (!g_joysticks.contains(id)) {
                    if (SDL_Joystick *stick = SDL_OpenJoystick(id)) {
                        g_joysticks.emplace(id, stick);
                    }
                }
            }
            for (auto it = g_known.begin(); it != g_known.end();) {
                if (present.contains(*it)) {
                    ++it;
                    continue;
                }
                g_events.push_back(Event{EventKind::Disconnected, *it});
                if (const auto pad = g_gamepads.find(*it); pad != g_gamepads.end()) {
                    SDL_CloseGamepad(pad->second);
                    g_gamepads.erase(pad);
                }
                if (const auto stick = g_joysticks.find(*it); stick != g_joysticks.end()) {
                    SDL_CloseJoystick(stick->second);
                    g_joysticks.erase(stick);
                }
                it = g_known.erase(it);
            }
        }

        [[nodiscard]] DeviceKind kind_of(SDL_GamepadType type) noexcept {
            switch (type) {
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
                // SDL_GAMEPAD_TYPE_STEAM exists only in newer SDL3 than the 3.4.10 this project pins; its value is 12.
                case static_cast<SDL_GamepadType>(12): return DeviceKind::Steam;
                default: return DeviceKind::Unknown;
            }
        }

        [[nodiscard]] DeviceClass class_of(SDL_JoystickType type) noexcept {
            switch (type) {
                case SDL_JOYSTICK_TYPE_GAMEPAD: return DeviceClass::Gamepad;
                case SDL_JOYSTICK_TYPE_WHEEL: return DeviceClass::Wheel;
                case SDL_JOYSTICK_TYPE_FLIGHT_STICK: return DeviceClass::FlightStick;
                case SDL_JOYSTICK_TYPE_ARCADE_STICK:
                case SDL_JOYSTICK_TYPE_ARCADE_PAD: return DeviceClass::ArcadeStick;
                case SDL_JOYSTICK_TYPE_THROTTLE: return DeviceClass::Throttle;
                case SDL_JOYSTICK_TYPE_GUITAR: return DeviceClass::Guitar;
                case SDL_JOYSTICK_TYPE_DRUM_KIT: return DeviceClass::DrumKit;
                case SDL_JOYSTICK_TYPE_DANCE_PAD: return DeviceClass::DancePad;
                default: return DeviceClass::Other;
            }
        }

        [[nodiscard]] Connection connection_of(SDL_JoystickConnectionState state) noexcept {
            return state == SDL_JOYSTICK_CONNECTION_WIRED      ? Connection::Wired
                   : state == SDL_JOYSTICK_CONNECTION_WIRELESS ? Connection::Wireless
                                                               : Connection::Unknown;
        }

        [[nodiscard]] SDL_SensorType sensor_type(SensorKind kind) noexcept {
            return kind == SensorKind::Accelerometer ? SDL_SENSOR_ACCEL : SDL_SENSOR_GYRO;
        }

        [[nodiscard]] u16 strength(f32 value) noexcept {
            return static_cast<u16>(std::clamp(value, 0.0f, 1.0f) * 65535.0f + 0.5f);
        }

        [[nodiscard]] expected<SDL_Gamepad *, WindowError> pad_for(u32 id) noexcept {
            if (!ensure_started()) {
                return unexpected(failure(WindowErrorCode::BackendUnavailable, "SDL3 could not start its gamepad subsystem."));
            }
            refresh_locked();
            const auto found = g_gamepads.find(id);
            if (found == g_gamepads.end()) {
                return unexpected(WindowError{WindowErrorCode::InvalidArgument, "No such gamepad is connected."});
            }
            return found->second;
        }

        [[nodiscard]] expected<void, WindowError> result_of(bool ok, const char *fallback) noexcept {
            return ok ? expected<void, WindowError>{} : unexpected(failure(WindowErrorCode::Unsupported, fallback));
        }

    } // namespace

    namespace Detail {

        std::mutex &gamepad_mutex() noexcept {
            return g_mutex;
        }

        expected<SDL_Gamepad *, WindowError> pad_locked(u32 id) noexcept {
            return pad_for(id);
        }

        WindowError sdl_failure(WindowErrorCode code, const char *fallback) noexcept {
            return failure(code, fallback);
        }

    } // namespace Detail

    expected<std::vector<Info>, WindowError> list() noexcept {
        const std::lock_guard lock{g_mutex};
        if (!ensure_started()) {
            return unexpected(failure(WindowErrorCode::BackendUnavailable, "SDL3 could not start its gamepad subsystem."));
        }
        refresh_locked();
        std::vector<Info> out;
        try {
            for (const u32 id : g_known) {
                Info info;
                info.id = id;
                const auto pad = g_gamepads.find(id);
                if (pad != g_gamepads.end()) {
                    SDL_Gamepad *g = pad->second;
                    info.mapped = true;
                    if (const char *name = SDL_GetGamepadName(g)) {
                        info.name = name;
                    }
                    info.kind = kind_of(SDL_GetGamepadType(g));
                    info.vendor = SDL_GetGamepadVendor(g);
                    info.product = SDL_GetGamepadProduct(g);
                    info.connection = connection_of(SDL_GetGamepadConnectionState(g));
                    info.player_index = SDL_GetGamepadPlayerIndex(g);
                    info.has_accelerometer = SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL);
                    info.has_gyroscope = SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO);
                    info.has_touchpad = SDL_GetNumGamepadTouchpads(g) > 0;
                    const SDL_PropertiesID properties = SDL_GetGamepadProperties(g);
                    info.has_rumble = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
                    info.has_trigger_rumble = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false);
                    info.has_led = SDL_GetBooleanProperty(properties, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
                    int percent = -1;
                    const SDL_PowerState power = SDL_GetGamepadPowerInfo(g, &percent);
                    info.battery_percent = power == SDL_POWERSTATE_ON_BATTERY || power == SDL_POWERSTATE_CHARGING ? percent : -1;
                    info.charging = power == SDL_POWERSTATE_CHARGING;
                } else if (const auto stick = g_joysticks.find(id); stick != g_joysticks.end()) {
                    SDL_Joystick *j = stick->second;
                    info.device_class = class_of(SDL_GetJoystickType(j));
                    if (const char *name = SDL_GetJoystickName(j)) {
                        info.name = name;
                    }
                    info.vendor = SDL_GetJoystickVendor(j);
                    info.product = SDL_GetJoystickProduct(j);
                    info.connection = connection_of(SDL_GetJoystickConnectionState(j));
                    info.player_index = SDL_GetJoystickPlayerIndex(j);
                    const SDL_PropertiesID properties = SDL_GetJoystickProperties(j);
                    info.has_rumble = SDL_GetBooleanProperty(properties, SDL_PROP_JOYSTICK_CAP_RUMBLE_BOOLEAN, false);
                    info.has_led = SDL_GetBooleanProperty(properties, SDL_PROP_JOYSTICK_CAP_RGB_LED_BOOLEAN, false);
                }
                out.push_back(std::move(info));
            }
            for (const GameInputBackend::Device &device : GameInputBackend::devices()) {
                Info info;
                info.id = device.id;
                info.name = device.name;
                info.kind = device.kind;
                info.vendor = device.vendor;
                info.product = device.product;
                info.mapped = true;
                info.has_rumble = device.rumble;
                info.has_trigger_rumble = device.trigger_rumble;
                info.has_accelerometer = device.accelerometer;
                info.has_gyroscope = device.gyroscope;
                info.has_led = device.lighting_groups != 0;
                const auto surfaces = GameInputBackend::touch_surfaces(device.id);
                info.has_touchpad = std::any_of(surfaces.begin(), surfaces.end(),
                                                [](const GameInputBackend::TouchSurfaceInfo &s) { return s.surface != TouchSurface::Touchscreen; });
                if (const auto battery = GameInputBackend::battery(device.id)) {
                    info.battery_percent = battery->percent;
                    info.charging = battery->charging;
                }
                out.push_back(std::move(info));
            }
            // Raw controllers GameInput has and SDL does not (wheels, flight sticks, arcade sticks): SDL's listing wins where both have one.
            std::set<std::pair<u16, u16>> sdl_ids;
            for (const Info &listed : out) {
                sdl_ids.insert({listed.vendor, listed.product});
            }
            for (const GameInputBackend::Controller &controller : GameInputBackend::controllers()) {
                if (sdl_ids.contains({controller.vendor, controller.product})) {
                    continue;
                }
                Info info;
                info.id = controller.id;
                info.name = controller.name;
                info.vendor = controller.vendor;
                info.product = controller.product;
                info.mapped = false;
                info.has_rumble = controller.rumble;
                switch (controller.controller_class) {
                    case GameInputBackend::ControllerClass::Wheel: info.device_class = DeviceClass::Wheel; break;
                    case GameInputBackend::ControllerClass::FlightStick: info.device_class = DeviceClass::FlightStick; break;
                    case GameInputBackend::ControllerClass::ArcadeStick: info.device_class = DeviceClass::ArcadeStick; break;
                    default: info.device_class = DeviceClass::Other; break;
                }
                out.push_back(std::move(info));
            }
        } catch (...) {
            return unexpected(WindowError{WindowErrorCode::OutOfMemory, "Out of memory listing gamepads."});
        }
        return out;
    }

    std::optional<State> state(u32 id) noexcept {
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::state(id);
        }
        const std::lock_guard lock{g_mutex};
        const auto pad = pad_for(id);
        if (!pad) {
            return std::nullopt;
        }
        State out;
        for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
            if (SDL_GetGamepadButton(*pad, static_cast<SDL_GamepadButton>(button))) {
                out.buttons |= 1u << button;
            }
        }
        for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; ++axis) {
            const Sint16 raw = SDL_GetGamepadAxis(*pad, static_cast<SDL_GamepadAxis>(axis));
            out.axes[static_cast<usize>(axis)] = raw < 0 ? static_cast<f32>(raw) / 32768.0f : static_cast<f32>(raw) / 32767.0f;
        }
        return out;
    }

    std::optional<RawState> raw_state(u32 id) noexcept {
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::controller_state(id); // a gamepad is read through `state`; this is for wheels, sticks and the like
        }
        const std::lock_guard lock{g_mutex};
        if (!ensure_started()) {
            return std::nullopt;
        }
        refresh_locked();
        SDL_Joystick *stick = nullptr;
        if (const auto found = g_joysticks.find(id); found != g_joysticks.end()) {
            stick = found->second;
        } else if (const auto pad = g_gamepads.find(id); pad != g_gamepads.end()) {
            stick = SDL_GetGamepadJoystick(pad->second); // a mapped pad's hardware view
        }
        if (stick == nullptr) {
            return std::nullopt;
        }
        try {
            RawState out;
            for (int i = 0; i < SDL_GetNumJoystickAxes(stick); ++i) {
                const Sint16 raw = SDL_GetJoystickAxis(stick, i);
                out.axes.push_back(raw < 0 ? static_cast<f32>(raw) / 32768.0f : static_cast<f32>(raw) / 32767.0f);
            }
            for (int i = 0; i < SDL_GetNumJoystickButtons(stick); ++i) {
                out.buttons.push_back(SDL_GetJoystickButton(stick, i) ? 1 : 0);
            }
            for (int i = 0; i < SDL_GetNumJoystickHats(stick); ++i) {
                out.hats.push_back(SDL_GetJoystickHat(stick, i));
            }
            return out;
        } catch (...) {
            return std::nullopt;
        }
    }

    std::vector<Event> take_events() noexcept {
        const std::lock_guard lock{g_mutex};
        if (ensure_started()) {
            refresh_locked();
        }
        std::vector<Event> out;
        out.swap(g_events);
        try {
            for (const GameInputBackend::Change &change : GameInputBackend::take_changes()) {
                if (change.pad) { // keyboards, mice and touch surfaces are not gamepad events
                    out.push_back(Event{change.connected ? EventKind::Connected : EventKind::Disconnected, change.id});
                }
            }
        } catch (...) {
        }
        return out;
    }

    expected<void, WindowError> rumble(u32 id, f32 low_frequency, f32 high_frequency, u32 duration_ms) noexcept {
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::rumble(id, low_frequency, high_frequency, -1.0f, -1.0f, duration_ms)
                       ? expected<void, WindowError>{}
                       : unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad cannot rumble."});
        }
        const std::lock_guard lock{g_mutex};
        const auto pad = pad_for(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        return result_of(SDL_RumbleGamepad(*pad, strength(low_frequency), strength(high_frequency), duration_ms), "This gamepad cannot rumble.");
    }

    expected<void, WindowError> rumble_triggers(u32 id, f32 left, f32 right, u32 duration_ms) noexcept {
        expected<void, WindowError> done = unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no trigger motors."});
        if (GameInputBackend::owns(id)) {
            return GameInputBackend::rumble(id, -1.0f, -1.0f, left, right, duration_ms) ? expected<void, WindowError>{} : done;
        }
        {
            const std::lock_guard lock{g_mutex};
            const auto pad = pad_for(id);
            if (!pad) {
                return unexpected(pad.error());
            }
            done = result_of(SDL_RumbleGamepadTriggers(*pad, strength(left), strength(right), duration_ms), "This gamepad has no trigger motors.");
        }
        // Steam Input drives the impulse triggers of a pad it owns when the virtual pad SDL sees has none. (Outside the lock: Steam asks SDL
        // which pad it owns.)
        if (!done && SteamInput::route_rumble(id, 0.0f, 0.0f, left, right, duration_ms)) {
            return {};
        }
        return done;
    }

    expected<void, WindowError> set_led(u32 id, u8 red, u8 green, u8 blue) noexcept {
        if (GameInputBackend::owns(id)) {
            return unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no light."});
        }
        const std::lock_guard lock{g_mutex};
        const auto pad = pad_for(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        return result_of(SDL_SetGamepadLED(*pad, red, green, blue), "This gamepad has no light.");
    }

    expected<void, WindowError> set_player_index(u32 id, i32 player_index) noexcept {
        if (GameInputBackend::owns(id)) {
            return unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no player indicator."});
        }
        const std::lock_guard lock{g_mutex};
        const auto pad = pad_for(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        return result_of(SDL_SetGamepadPlayerIndex(*pad, player_index), "This gamepad has no player indicator.");
    }

    expected<void, WindowError> set_sensor_enabled(u32 id, SensorKind sensor, bool enabled) noexcept {
        if (GameInputBackend::owns(id)) {
            // GameInput's sensors are always on; asking for one the pad has succeeds.
            const auto device = GameInputBackend::device(id);
            const bool has = device && (sensor == SensorKind::Accelerometer ? device->accelerometer : device->gyroscope);
            return has || !enabled ? expected<void, WindowError>{} : unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no such sensor."});
        }
        const std::lock_guard lock{g_mutex};
        const auto pad = pad_for(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        return result_of(SDL_SetGamepadSensorEnabled(*pad, sensor_type(sensor), enabled), "This gamepad has no such sensor.");
    }

    expected<std::array<f32, 3>, WindowError> sensor(u32 id, SensorKind kind) noexcept {
        if (GameInputBackend::owns(id)) {
            if (const auto data = GameInputBackend::sensor(id, kind)) {
                return *data;
            }
            return unexpected(WindowError{WindowErrorCode::Unsupported, "This gamepad has no such sensor."});
        }
        const std::lock_guard lock{g_mutex};
        const auto pad = pad_for(id);
        if (!pad) {
            return unexpected(pad.error());
        }
        std::array<f32, 3> data{};
        if (!SDL_GetGamepadSensorData(*pad, sensor_type(kind), data.data(), 3)) {
            return unexpected(failure(WindowErrorCode::Unsupported, "This gamepad has no such sensor, or it is not enabled."));
        }
        return data;
    }

} // namespace SFT::WindowManager::Gamepads
