#include <WindowManager/SteamInput.hpp>

#include <Foundation/DynamicLibrary.hpp>

#include <SDL3/SDL.h>

#include <WindowManager/GamepadInternal.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

namespace SFT::WindowManager::SteamInput {

    namespace {

        // The Steamworks flat API, declared by hand (the SDK's headers are not redistributable). Every function takes the
        // ISteamInput pointer first. Struct layouts follow isteaminput.h.
        struct InputDigitalActionData {
            bool state;
            bool active;
        };
        struct InputAnalogActionData {
            int mode;
            float x;
            float y;
            bool active;
        };
        struct InputMotionData {
            float rot_quat_x, rot_quat_y, rot_quat_z, rot_quat_w;
            float pos_accel_x, pos_accel_y, pos_accel_z;
            float rot_vel_x, rot_vel_y, rot_vel_z;
        };

        constexpr usize kMaxControllers = 16;
        constexpr usize kMaxOrigins = 8;
        constexpr u32 kTriggerMaskLeft = 0x01;
        constexpr u32 kTriggerMaskRight = 0x02;

        using SteamBool = bool;
        using GetInterfaceFn = void *(*)();
        using InitFn = SteamBool (*)(void *, SteamBool);
        using VoidFn = void (*)(void *);
        using RunFrameFn = void (*)(void *, SteamBool);
        using ConnectedFn = int (*)(void *, u64 *);
        using NameToHandleFn = u64 (*)(void *, const char *);
        using ActivateFn = void (*)(void *, u64, u64);
        using DigitalDataFn = InputDigitalActionData (*)(void *, u64, u64);
        using AnalogDataFn = InputAnalogActionData (*)(void *, u64, u64);
        using OriginsFn = int (*)(void *, u64, u64, u64, int *);
        using OriginStringFn = const char *(*)(void *, int);
        using GlyphFn = const char *(*)(void *, int, int, u32);
        using TypeFn = int (*)(void *, u64);
        using IndexFn = int (*)(void *, u64);
        using VibrationFn = void (*)(void *, u64, unsigned short, unsigned short);
        using VibrationExFn = void (*)(void *, u64, unsigned short, unsigned short, unsigned short, unsigned short);
        using LedFn = void (*)(void *, u64, u8, u8, u8, unsigned int);
        using TriggerFn = void (*)(void *, u64, const void *);
        using MotionFn = InputMotionData (*)(void *, u64);
        using PanelFn = SteamBool (*)(void *, u64);

        struct Api {
            Foundation::DynamicLibrary library;
            void *self = nullptr;
            RunFrameFn run_frame = nullptr;
            VoidFn shutdown = nullptr;
            ConnectedFn connected = nullptr;
            NameToHandleFn action_set = nullptr;
            NameToHandleFn digital_handle = nullptr;
            NameToHandleFn analog_handle = nullptr;
            ActivateFn activate = nullptr;
            ActivateFn activate_layer = nullptr;
            ActivateFn deactivate_layer = nullptr;
            DigitalDataFn digital_data = nullptr;
            AnalogDataFn analog_data = nullptr;
            OriginsFn digital_origins = nullptr;
            OriginsFn analog_origins = nullptr;
            OriginStringFn origin_string = nullptr;
            GlyphFn glyph_png = nullptr;
            TypeFn input_type = nullptr;
            IndexFn gamepad_index = nullptr;
            VibrationFn vibration = nullptr;
            VibrationExFn vibration_ex = nullptr;
            LedFn led = nullptr;
            TriggerFn trigger = nullptr;
            MotionFn motion = nullptr;
            PanelFn panel = nullptr;
            bool owns_steam = false;
        };

        std::mutex g_mutex;
        Api g_api;
        bool g_attached = false;
        /// When a vibration set with a duration ends, per controller.
        std::map<u64, std::chrono::steady_clock::time_point> g_rumble_until;

        template <class Fn>
        [[nodiscard]] Fn flat(const Foundation::DynamicLibrary &library, const char *name) noexcept {
            return library.symbol_as<Fn>(name);
        }

        [[nodiscard]] unsigned short speed(f32 value) noexcept {
            return static_cast<unsigned short>(std::clamp(value, 0.0f, 1.0f) * 65535.0f + 0.5f);
        }

        [[nodiscard]] int zone_of(f32 position) noexcept {
            return std::clamp(static_cast<int>(std::lround(std::clamp(position, 0.0f, 1.0f) * 9.0f)), 0, 9);
        }

        [[nodiscard]] u8 strength8(f32 strength) noexcept {
            return static_cast<u8>(std::clamp(static_cast<int>(std::lround(std::clamp(strength, 0.0f, 1.0f) * 8.0f)), 0, 8));
        }

        // ScePadTriggerEffectMode
        constexpr i32 kModeOff = 0;
        constexpr i32 kModeFeedback = 1;
        constexpr i32 kModeWeapon = 2;
        constexpr i32 kModeVibration = 3;
        constexpr i32 kModeMultiFeedback = 4;
        constexpr i32 kModeSlope = 5;
        constexpr i32 kModeMultiVibration = 6;

        constexpr usize kCommandSize = 56; // mode (4) + padding (4) + the 48-byte parameter union
        constexpr usize kParamSize = 8 + 2 * kCommandSize;
        static_assert(kParamSize == 120, "ScePadTriggerEffectParam is 120 bytes");

        void write_command(u8 *command, const Gamepads::TriggerEffect &effect) noexcept {
            using Kind = Gamepads::TriggerEffectKind;
            i32 mode = kModeOff;
            u8 *data = command + 8;
            const int start = zone_of(effect.position);
            const int end = zone_of(effect.end_position);
            switch (effect.kind) {
                case Kind::Off: break;
                case Kind::Feedback:
                    if (strength8(effect.strength) > 0) {
                        mode = kModeFeedback;
                        data[0] = static_cast<u8>(start);
                        data[1] = strength8(effect.strength);
                    }
                    break;
                case Kind::Weapon:
                    if (strength8(effect.strength) > 0) {
                        mode = kModeWeapon;
                        const int a = std::clamp(start, 2, 7);
                        data[0] = static_cast<u8>(a);
                        data[1] = static_cast<u8>(std::clamp(end, a + 1, 8));
                        data[2] = strength8(effect.strength);
                    }
                    break;
                case Kind::Vibration:
                case Kind::Galloping:
                case Kind::Machine: {
                    // Steam's interface knows one vibration; the pulsing kinds run as it at their frequency.
                    const f32 amplitude = effect.kind == Kind::Vibration ? effect.amplitude : std::max(effect.strength, effect.snap_strength);
                    if (strength8(amplitude) > 0 && effect.frequency > 0.0f) {
                        mode = kModeVibration;
                        data[0] = static_cast<u8>(start);
                        data[1] = strength8(amplitude);
                        data[2] = static_cast<u8>(std::clamp(static_cast<int>(std::lround(effect.frequency)), 0, 255));
                    }
                    break;
                }
                case Kind::Bow:
                case Kind::Slope: {
                    // A slope builds up between two positions; a bow is a slope that lets go at its end, so it holds its last strength.
                    const int a = std::min(start, end);
                    const int b = std::max(start, end);
                    const f32 first = effect.kind == Kind::Bow ? 0.0f : effect.start_strength;
                    if (b > a && (strength8(first) > 0 || strength8(effect.strength) > 0)) {
                        mode = kModeSlope;
                        data[0] = static_cast<u8>(std::min(a, 8));
                        data[1] = static_cast<u8>(std::clamp(b, a + 1, 9));
                        data[2] = static_cast<u8>(std::max<int>(strength8(first), 1));
                        data[3] = static_cast<u8>(std::max<int>(strength8(effect.strength), 1));
                    }
                    break;
                }
                case Kind::MultiFeedback: {
                    bool any = false;
                    for (usize zone = 0; zone < 10; ++zone) {
                        data[zone] = strength8(effect.strengths[zone]);
                        any = any || data[zone] > 0;
                    }
                    mode = any ? kModeMultiFeedback : kModeOff;
                    break;
                }
                case Kind::MultiVibration: {
                    bool any = false;
                    data[0] = static_cast<u8>(std::clamp(static_cast<int>(std::lround(effect.frequency)), 0, 255));
                    for (usize zone = 0; zone < 10; ++zone) {
                        data[1 + zone] = strength8(effect.amplitudes[zone]);
                        any = any || data[1 + zone] > 0;
                    }
                    mode = any && data[0] > 0 ? kModeMultiVibration : kModeOff;
                    break;
                }
            }
            if (mode == kModeOff) {
                std::memset(data, 0, 48);
            }
            std::memcpy(command, &mode, sizeof(mode));
        }

        template <class Fn>
        [[nodiscard]] bool with_api(Fn &&fn) noexcept {
            const std::lock_guard lock{g_mutex};
            if (!g_attached) {
                return false;
            }
            fn(g_api);
            return true;
        }

        [[nodiscard]] std::optional<Handle> handle_locked(u32 sdl_id) noexcept {
            const std::lock_guard lock{Gamepads::Detail::gamepad_mutex()};
            const auto pad = Gamepads::Detail::pad_locked(sdl_id);
            if (!pad) {
                return std::nullopt;
            }
            const u64 handle = SDL_GetGamepadSteamHandle(*pad);
            return handle != 0 ? std::optional<Handle>{handle} : std::nullopt;
        }

    } // namespace

    std::array<u8, 120> encode_trigger_param(const Gamepads::TriggerEffect &left, const Gamepads::TriggerEffect &right) noexcept {
        std::array<u8, 120> out{};
        out[0] = static_cast<u8>(kTriggerMaskLeft | kTriggerMaskRight);
        write_command(out.data() + 8, left);
        write_command(out.data() + 8 + kCommandSize, right);
        return out;
    }

    bool attach(const Options &options) noexcept {
        const std::lock_guard lock{g_mutex};
        if (g_attached) {
            return true;
        }
        try {
            Api api;
            const std::string path = !options.library_path.empty() ? options.library_path
#if defined(_WIN32)
                                                                    : std::string{"steam_api64.dll"};
#elif defined(__APPLE__)
                                                                    : std::string{"libsteam_api.dylib"};
#else
                                                                    : std::string{"libsteam_api.so"};
#endif
            if (!api.library.load(path)) {
                return false;
            }
            const auto &lib = api.library;
            if (options.init_steam) {
                if (const auto init = flat<SteamBool (*)()>(lib, "SteamAPI_Init")) {
                    api.owns_steam = init();
                    if (!api.owns_steam) {
                        return false;
                    }
                }
            }
            if (const auto running = flat<SteamBool (*)()>(lib, "SteamAPI_IsSteamRunning"); running != nullptr && !running()) {
                return false;
            }
            // The accessor carries the interface version; try the newest first.
            for (const char *name : {"SteamAPI_SteamInput_v008", "SteamAPI_SteamInput_v007", "SteamAPI_SteamInput_v006", "SteamAPI_SteamInput_v005"}) {
                if (const auto get = flat<GetInterfaceFn>(lib, name)) {
                    api.self = get();
                    if (api.self != nullptr) {
                        break;
                    }
                }
            }
            if (api.self == nullptr) {
                return false;
            }
            const auto init = flat<InitFn>(lib, "SteamAPI_ISteamInput_Init");
            if (init == nullptr || !init(api.self, options.explicit_run_frame)) {
                return false;
            }
            api.run_frame = flat<RunFrameFn>(lib, "SteamAPI_ISteamInput_RunFrame");
            api.shutdown = flat<VoidFn>(lib, "SteamAPI_ISteamInput_Shutdown");
            api.connected = flat<ConnectedFn>(lib, "SteamAPI_ISteamInput_GetConnectedControllers");
            api.action_set = flat<NameToHandleFn>(lib, "SteamAPI_ISteamInput_GetActionSetHandle");
            api.digital_handle = flat<NameToHandleFn>(lib, "SteamAPI_ISteamInput_GetDigitalActionHandle");
            api.analog_handle = flat<NameToHandleFn>(lib, "SteamAPI_ISteamInput_GetAnalogActionHandle");
            api.activate = flat<ActivateFn>(lib, "SteamAPI_ISteamInput_ActivateActionSet");
            api.activate_layer = flat<ActivateFn>(lib, "SteamAPI_ISteamInput_ActivateActionSetLayer");
            api.deactivate_layer = flat<ActivateFn>(lib, "SteamAPI_ISteamInput_DeactivateActionSetLayer");
            api.digital_data = flat<DigitalDataFn>(lib, "SteamAPI_ISteamInput_GetDigitalActionData");
            api.analog_data = flat<AnalogDataFn>(lib, "SteamAPI_ISteamInput_GetAnalogActionData");
            api.digital_origins = flat<OriginsFn>(lib, "SteamAPI_ISteamInput_GetDigitalActionOrigins");
            api.analog_origins = flat<OriginsFn>(lib, "SteamAPI_ISteamInput_GetAnalogActionOrigins");
            api.origin_string = flat<OriginStringFn>(lib, "SteamAPI_ISteamInput_GetStringForActionOrigin");
            api.glyph_png = flat<GlyphFn>(lib, "SteamAPI_ISteamInput_GetGlyphPNGForActionOrigin");
            api.input_type = flat<TypeFn>(lib, "SteamAPI_ISteamInput_GetInputTypeForHandle");
            api.gamepad_index = flat<IndexFn>(lib, "SteamAPI_ISteamInput_GetGamepadIndexForController");
            api.vibration = flat<VibrationFn>(lib, "SteamAPI_ISteamInput_TriggerVibration");
            api.vibration_ex = flat<VibrationExFn>(lib, "SteamAPI_ISteamInput_TriggerVibrationExtended");
            api.led = flat<LedFn>(lib, "SteamAPI_ISteamInput_SetLEDColor");
            api.trigger = flat<TriggerFn>(lib, "SteamAPI_ISteamInput_SetDualSenseTriggerEffect");
            api.motion = flat<MotionFn>(lib, "SteamAPI_ISteamInput_GetMotionData");
            api.panel = flat<PanelFn>(lib, "SteamAPI_ISteamInput_ShowBindingPanel");
            g_api = std::move(api);
            g_attached = true;
            return true;
        } catch (...) {
            return false;
        }
    }

    bool available() noexcept {
        const std::lock_guard lock{g_mutex};
        return g_attached;
    }

    void detach() noexcept {
        const std::lock_guard lock{g_mutex};
        if (!g_attached) {
            return;
        }
        if (g_api.shutdown != nullptr) {
            g_api.shutdown(g_api.self);
        }
        g_api = Api{};
        g_rumble_until.clear();
        g_attached = false;
    }

    void run_frame() noexcept {
        const std::lock_guard lock{g_mutex};
        if (!g_attached) {
            return;
        }
        if (g_api.run_frame != nullptr) {
            g_api.run_frame(g_api.self, true);
        }
        // A rumble with a duration ends by itself.
        const auto now = std::chrono::steady_clock::now();
        for (auto it = g_rumble_until.begin(); it != g_rumble_until.end();) {
            if (now >= it->second) {
                if (g_api.vibration_ex != nullptr) {
                    g_api.vibration_ex(g_api.self, it->first, 0, 0, 0, 0);
                } else if (g_api.vibration != nullptr) {
                    g_api.vibration(g_api.self, it->first, 0, 0);
                }
                it = g_rumble_until.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::vector<Controller> controllers() noexcept {
        std::vector<Controller> out;
        const std::lock_guard lock{g_mutex};
        if (!g_attached || g_api.connected == nullptr) {
            return out;
        }
        try {
            std::array<u64, kMaxControllers> handles{};
            const int count = std::clamp(g_api.connected(g_api.self, handles.data()), 0, static_cast<int>(kMaxControllers));
            for (int i = 0; i < count; ++i) {
                Controller controller;
                controller.handle = handles[static_cast<usize>(i)];
                controller.type = static_cast<InputType>(g_api.input_type != nullptr ? std::clamp(g_api.input_type(g_api.self, controller.handle), 0, 14) : 0);
                controller.gamepad_index = g_api.gamepad_index != nullptr ? g_api.gamepad_index(g_api.self, controller.handle) : -1;
                out.push_back(controller);
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::optional<Handle> handle_for_gamepad(u32 sdl_id) noexcept {
        if (!available()) {
            return std::nullopt;
        }
        return handle_locked(sdl_id);
    }

    ActionSetHandle action_set(const std::string &name) noexcept {
        u64 out = 0;
        (void)with_api([&](Api &api) { out = api.action_set != nullptr ? api.action_set(api.self, name.c_str()) : 0; });
        return out;
    }

    ActionHandle digital_action(const std::string &name) noexcept {
        u64 out = 0;
        (void)with_api([&](Api &api) { out = api.digital_handle != nullptr ? api.digital_handle(api.self, name.c_str()) : 0; });
        return out;
    }

    ActionHandle analog_action(const std::string &name) noexcept {
        u64 out = 0;
        (void)with_api([&](Api &api) { out = api.analog_handle != nullptr ? api.analog_handle(api.self, name.c_str()) : 0; });
        return out;
    }

    void activate_action_set(Handle controller, ActionSetHandle set) noexcept {
        (void)with_api([&](Api &api) {
            if (api.activate != nullptr) {
                api.activate(api.self, controller, set);
            }
        });
    }

    void activate_action_set_layer(Handle controller, ActionSetHandle layer) noexcept {
        (void)with_api([&](Api &api) {
            if (api.activate_layer != nullptr) {
                api.activate_layer(api.self, controller, layer);
            }
        });
    }

    void deactivate_action_set_layer(Handle controller, ActionSetHandle layer) noexcept {
        (void)with_api([&](Api &api) {
            if (api.deactivate_layer != nullptr) {
                api.deactivate_layer(api.self, controller, layer);
            }
        });
    }

    DigitalAction read_digital(Handle controller, ActionHandle action) noexcept {
        DigitalAction out;
        (void)with_api([&](Api &api) {
            if (api.digital_data != nullptr) {
                const InputDigitalActionData data = api.digital_data(api.self, controller, action);
                out.active = data.active;
                out.pressed = data.state;
            }
        });
        return out;
    }

    AnalogAction read_analog(Handle controller, ActionHandle action) noexcept {
        AnalogAction out;
        (void)with_api([&](Api &api) {
            if (api.analog_data != nullptr) {
                const InputAnalogActionData data = api.analog_data(api.self, controller, action);
                out.active = data.active;
                out.x = data.x;
                out.y = data.y;
            }
        });
        return out;
    }

    std::vector<std::string> action_origin_names(Handle controller, ActionSetHandle set, ActionHandle action, bool analog) noexcept {
        std::vector<std::string> out;
        try {
            (void)with_api([&](Api &api) {
                OriginsFn origins = analog ? api.analog_origins : api.digital_origins;
                if (origins == nullptr || api.origin_string == nullptr) {
                    return;
                }
                std::array<int, kMaxOrigins> list{};
                const int count = std::clamp(origins(api.self, controller, set, action, list.data()), 0, static_cast<int>(kMaxOrigins));
                for (int i = 0; i < count; ++i) {
                    if (const char *name = api.origin_string(api.self, list[static_cast<usize>(i)])) {
                        out.emplace_back(name);
                    }
                }
            });
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::string action_glyph_path(Handle controller, ActionSetHandle set, ActionHandle action, bool analog, bool large) noexcept {
        std::string out;
        try {
            (void)with_api([&](Api &api) {
                OriginsFn origins = analog ? api.analog_origins : api.digital_origins;
                if (origins == nullptr || api.glyph_png == nullptr) {
                    return;
                }
                std::array<int, kMaxOrigins> list{};
                if (origins(api.self, controller, set, action, list.data()) > 0) {
                    // size 1 = medium, 2 = large; flags 0 = the default style.
                    if (const char *path = api.glyph_png(api.self, list[0], large ? 2 : 1, 0)) {
                        out = path;
                    }
                }
            });
        } catch (...) {
            out.clear();
        }
        return out;
    }

    bool show_binding_panel(Handle controller) noexcept {
        bool shown = false;
        (void)with_api([&](Api &api) {
            if (api.panel == nullptr) {
                return;
            }
            u64 handle = controller;
            if (handle == 0 && api.connected != nullptr) {
                std::array<u64, kMaxControllers> handles{};
                if (api.connected(api.self, handles.data()) > 0) {
                    handle = handles[0];
                }
            }
            shown = handle != 0 && api.panel(api.self, handle);
        });
        return shown;
    }

    bool rumble(Handle controller, f32 left, f32 right, f32 left_trigger, f32 right_trigger, u32 duration_ms) noexcept {
        bool done = false;
        const std::lock_guard lock{g_mutex};
        if (!g_attached) {
            return false;
        }
        if (g_api.vibration_ex != nullptr) {
            g_api.vibration_ex(g_api.self, controller, speed(left), speed(right), speed(left_trigger), speed(right_trigger));
            done = true;
        } else if (g_api.vibration != nullptr) {
            g_api.vibration(g_api.self, controller, speed(left), speed(right));
            done = true;
        }
        if (done) {
            try {
                g_rumble_until[controller] = std::chrono::steady_clock::now() + std::chrono::milliseconds(duration_ms);
            } catch (...) {
            }
        }
        return done;
    }

    bool set_led(Handle controller, u8 red, u8 green, u8 blue) noexcept {
        bool done = false;
        (void)with_api([&](Api &api) {
            if (api.led != nullptr) {
                api.led(api.self, controller, red, green, blue, 0u);
                done = true;
            }
        });
        return done;
    }

    bool reset_led(Handle controller) noexcept {
        bool done = false;
        (void)with_api([&](Api &api) {
            if (api.led != nullptr) {
                api.led(api.self, controller, 0, 0, 0, 1u); // k_ESteamInputLEDFlag_RestoreUserDefault
                done = true;
            }
        });
        return done;
    }

    bool set_trigger_effects(Handle controller, const Gamepads::TriggerEffect &left, const Gamepads::TriggerEffect &right) noexcept {
        bool done = false;
        const auto param = encode_trigger_param(left, right);
        (void)with_api([&](Api &api) {
            // 13 = a PlayStation 5 controller; Steam ignores the call for anything else, so do not claim the effect was applied.
            if (api.trigger != nullptr && api.input_type != nullptr && api.input_type(api.self, controller) == 13) {
                api.trigger(api.self, controller, param.data());
                done = true;
            }
        });
        return done;
    }

    std::optional<Motion> motion(Handle controller) noexcept {
        std::optional<Motion> out;
        (void)with_api([&](Api &api) {
            if (api.motion == nullptr) {
                return;
            }
            const InputMotionData data = api.motion(api.self, controller);
            Motion value;
            value.rotation = {data.rot_quat_x, data.rot_quat_y, data.rot_quat_z, data.rot_quat_w};
            value.acceleration = {data.pos_accel_x, data.pos_accel_y, data.pos_accel_z};
            value.angular_velocity = {data.rot_vel_x, data.rot_vel_y, data.rot_vel_z};
            out = value;
        });
        return out;
    }

    bool route_trigger_effect(u32 sdl_id, Gamepads::TriggerSide /*side*/, const Gamepads::TriggerEffect & /*effect*/) noexcept {
        if (!available()) {
            return false;
        }
        const auto handle = handle_locked(sdl_id);
        if (!handle) {
            return false;
        }
        // Steam takes both triggers in one call, so send what is set on each (the one just set is already stored).
        Gamepads::TriggerEffect left = Gamepads::active_trigger_effect(sdl_id, Gamepads::TriggerSide::Left).value_or(Gamepads::TriggerEffect{});
        Gamepads::TriggerEffect right = Gamepads::active_trigger_effect(sdl_id, Gamepads::TriggerSide::Right).value_or(Gamepads::TriggerEffect{});
        return set_trigger_effects(*handle, left, right);
    }

    bool route_rumble(u32 sdl_id, f32 left, f32 right, f32 left_trigger, f32 right_trigger, u32 duration_ms) noexcept {
        if (!available()) {
            return false;
        }
        const auto handle = handle_locked(sdl_id);
        return handle && rumble(*handle, left, right, left_trigger, right_trigger, duration_ms);
    }

    std::optional<Motion> route_motion(u32 sdl_id) noexcept {
        if (!available()) {
            return std::nullopt;
        }
        const auto handle = handle_locked(sdl_id);
        return handle ? motion(*handle) : std::nullopt;
    }

    std::optional<u32> gamepad_for_handle(Handle controller) noexcept {
        if (!available()) {
            return std::nullopt;
        }
        const auto listed = Gamepads::list();
        if (!listed) {
            return std::nullopt;
        }
        for (const Gamepads::Info &info : *listed) {
            if (const auto handle = handle_locked(info.id); handle && *handle == controller) {
                return info.id;
            }
        }
        return std::nullopt;
    }

    bool route_led(u32 sdl_id, u8 red, u8 green, u8 blue) noexcept {
        if (!available()) {
            return false;
        }
        const auto handle = handle_locked(sdl_id);
        return handle && set_led(*handle, red, green, blue);
    }

} // namespace SFT::WindowManager::SteamInput
