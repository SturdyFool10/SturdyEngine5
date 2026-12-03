/// C ABI implementation of the modern controller features: capabilities, adaptive triggers, touchpads, lights, labels, mappings, motion,
/// Steam Input and input actions (`WindowManager/GamepadFeatures.hpp`, `WindowManager/SteamInput.hpp`, `Engine/InputActions.hpp`).

#include <Foundation/Foundation.hpp>

#include <Async/Mutex.hpp>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <Engine/Engine.hpp>
#include <Engine/InputActions.hpp>
#include <WindowManager/Gamepad.hpp>
#include <WindowManager/GameInputBackend.hpp>
#include <WindowManager/GamepadFeatures.hpp>
#include <WindowManager/SteamInput.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace G = SFT::WindowManager::Gamepads;
    namespace Steam = SFT::WindowManager::SteamInput;
    namespace A = SFT::Engine::Actions;
    using SFT::u32;
    using SFT::u64;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyResult translate(const SFT::WindowManager::WindowError &error) noexcept {
        const bool unsupported = error.code == SFT::WindowManager::WindowErrorCode::Unsupported;
        const bool missing = error.code == SFT::WindowManager::WindowErrorCode::InvalidArgument;
        return set_error(unsupported || missing ? STURDY_ERROR_NOT_AVAILABLE : STURDY_ERROR_INTERNAL, std::string{error.message}.c_str());
    }

    [[nodiscard]] SturdyResult from_status(const std::expected<void, SFT::WindowManager::WindowError> &status) noexcept {
        return status ? STURDY_OK : translate(status.error());
    }

    [[nodiscard]] SturdyBool flag(bool value) noexcept { return value ? STURDY_TRUE : STURDY_FALSE; }

    [[nodiscard]] SturdyResult need_out(const void *pointer) noexcept {
        return pointer == nullptr ? set_error(STURDY_ERROR_INVALID_ARGUMENT, "pointer argument must not be null") : STURDY_OK;
    }

    [[nodiscard]] SturdyResult steam_missing() noexcept {
        return set_error(STURDY_ERROR_NOT_AVAILABLE, "Steam Input is not available (Steam is not running, or sturdy_input_set_steam_input_enabled was not called)");
    }

    [[nodiscard]] bool kind_ok(SturdyGamepadKind kind) noexcept {
        return static_cast<uint32_t>(kind) <= static_cast<uint32_t>(STURDY_GAMEPAD_KIND_STEAM);
    }

    [[nodiscard]] G::DeviceKind device_kind(SturdyGamepadKind kind) noexcept {
        return static_cast<G::DeviceKind>(static_cast<uint32_t>(kind));
    }

    [[nodiscard]] bool effect_ok(const SturdyGamepadTriggerEffect &effect) noexcept {
        return effect.struct_size >= sizeof(SturdyGamepadTriggerEffect) &&
               static_cast<uint32_t>(effect.kind) <= static_cast<uint32_t>(STURDY_GAMEPAD_TRIGGER_EFFECT_MULTI_VIBRATION);
    }

    [[nodiscard]] G::TriggerEffect to_effect(const SturdyGamepadTriggerEffect &in) noexcept {
        G::TriggerEffect out;
        out.kind = static_cast<G::TriggerEffectKind>(static_cast<uint32_t>(in.kind));
        out.position = in.position;
        out.end_position = in.end_position;
        out.strength = in.strength;
        out.start_strength = in.start_strength;
        out.snap_strength = in.snap_strength;
        out.amplitude = in.amplitude;
        out.frequency = in.frequency;
        out.period = in.period;
        out.first_foot = in.first_foot;
        out.second_foot = in.second_foot;
        std::copy(std::begin(in.strengths), std::end(in.strengths), out.strengths.begin());
        std::copy(std::begin(in.amplitudes), std::end(in.amplitudes), out.amplitudes.begin());
        return out;
    }

    // -- Action maps --

    struct MapRegistry {
        std::map<u64, std::unique_ptr<A::ActionMap>> maps;
    };

    SFT::Async::Mutex<MapRegistry> &registry() {
        static SFT::Async::Mutex<MapRegistry> instance;
        return instance;
    }

    /// Resolves a map handle and runs `fn(map)` with the registry locked.
    template <class Fn>
    [[nodiscard]] SturdyResult with_map(SturdyInputActionMap handle, Fn &&fn) noexcept {
        void *pointer = nullptr;
        if (const SturdyResult resolved = resolve_handle(handle.token, HandleKind::InputActionMap, &pointer); resolved != STURDY_OK) {
            return resolved;
        }
        auto reg = registry().lock();
        const auto found = reg->maps.find(handle.token);
        if (found == reg->maps.end()) {
            return set_error(STURDY_ERROR_HANDLE_EXPIRED, "the input action map was destroyed");
        }
        return fn(*found->second);
    }

    [[nodiscard]] SturdyResult add_map(std::unique_ptr<A::ActionMap> map, SturdyInputActionMap *out) {
        void *pointer = map.get();
        const u64 token = mint_handle(HandleKind::InputActionMap, pointer);
        {
            auto reg = registry().lock();
            reg->maps.emplace(token, std::move(map));
        }
        out->token = token;
        return STURDY_OK;
    }

    [[nodiscard]] bool binding_ok(const SturdyInputBinding &binding) noexcept {
        return binding.struct_size >= sizeof(SturdyInputBinding) &&
               static_cast<uint32_t>(binding.control_kind) <= static_cast<uint32_t>(STURDY_INPUT_CONTROL_TOUCHPAD_AXIS) && binding.half >= -1 &&
               binding.half <= 1 && static_cast<uint32_t>(binding.family) <= static_cast<uint32_t>(STURDY_GAMEPAD_FAMILY_GENERIC);
    }

    [[nodiscard]] A::Binding to_binding(const SturdyInputBinding &in) noexcept {
        A::Binding out;
        out.control.kind = static_cast<A::Control::Kind>(static_cast<uint32_t>(in.control_kind));
        out.control.index = in.index;
        out.control.direction = static_cast<SFT::u8>(in.direction);
        out.control.half = static_cast<SFT::i8>(in.half);
        out.control.invert = in.invert != STURDY_FALSE;
        out.control.range_min = in.range_min;
        out.control.range_max = in.range_max;
        out.filter.device = in.device;
        out.filter.family = static_cast<G::Family>(static_cast<uint32_t>(in.family));
        out.scale = in.scale;
        return out;
    }

    void from_control(const A::Control &control, SturdyInputBinding *out) noexcept {
        sturdy_input_binding_init(out);
        out->control_kind = static_cast<SturdyInputControlKind>(static_cast<uint32_t>(control.kind));
        out->index = control.index;
        out->direction = control.direction;
        out->half = control.half;
        out->invert = flag(control.invert);
        out->range_min = control.range_min;
        out->range_max = control.range_max;
    }

    template <typename Fn>
    [[nodiscard]] SturdyResult with_engine_input(SturdyEngine engine, Fn &&fn) noexcept {
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult status = SFT::Ffi::resolve_engine(engine, &resolved); status != STURDY_OK) {
            return status;
        }
        return fn(resolved->input_state());
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_gamepad_capabilities(uint32_t id, SturdyGamepadCapabilities *out_capabilities) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_capabilities); checked != STURDY_OK) {
            return checked;
        }
        const auto caps = G::capabilities(id);
        if (!caps) {
            return translate(caps.error());
        }
        *out_capabilities = SturdyGamepadCapabilities{};
        out_capabilities->struct_size = sizeof(SturdyGamepadCapabilities);
        out_capabilities->family = static_cast<SturdyGamepadFamily>(static_cast<uint32_t>(caps->family));
        out_capabilities->kind = static_cast<SturdyGamepadKind>(static_cast<uint32_t>(caps->kind));
        out_capabilities->buttons_present = caps->buttons_present;
        out_capabilities->rumble = flag(caps->rumble);
        out_capabilities->trigger_rumble = flag(caps->trigger_rumble);
        out_capabilities->adaptive_triggers = flag(caps->adaptive_triggers);
        out_capabilities->hd_haptics = flag(caps->hd_haptics);
        out_capabilities->rgb_led = flag(caps->rgb_led);
        out_capabilities->mono_led = flag(caps->mono_led);
        out_capabilities->player_led = flag(caps->player_led);
        out_capabilities->mic_led = flag(caps->mic_led);
        out_capabilities->accelerometer = flag(caps->accelerometer);
        out_capabilities->gyroscope = flag(caps->gyroscope);
        out_capabilities->battery = flag(caps->battery);
        out_capabilities->wireless = flag(caps->wireless);
        out_capabilities->steam_input = flag(caps->backend == G::Backend::SdlWithSteamInput);
        out_capabilities->backend = static_cast<SturdyGamepadBackend>(static_cast<uint32_t>(caps->backend));
        out_capabilities->lighting_groups = caps->lighting_groups;
        out_capabilities->haptic_motors = caps->haptic_motors;
        out_capabilities->player_led_count = caps->player_led_count;
        out_capabilities->touchpad_count = caps->touchpad_count;
        out_capabilities->touchpad_fingers = caps->touchpad_fingers;
        out_capabilities->firmware = caps->firmware;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_game_input_status(SturdyGameInputStatus *out_status) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_status); checked != STURDY_OK) {
            return checked;
        }
        // Listing starts the gamepad service, and with it GameInput where the build has it.
        (void)G::list();
        *out_status = SturdyGameInputStatus{};
        out_status->struct_size = sizeof(SturdyGameInputStatus);
        out_status->api_version = G::GameInputBackend::api_version();
        out_status->built = flag(out_status->api_version != 0);
        out_status->running = flag(G::GameInputBackend::available());
        out_status->pad_count = static_cast<uint32_t>(G::GameInputBackend::devices().size());
        return STURDY_OK;
    });
}

void STURDY_ABI_CALL sturdy_gamepad_trigger_effect_init(SturdyGamepadTriggerEffect *effect) {
    if (effect == nullptr) {
        return;
    }
    *effect = SturdyGamepadTriggerEffect{};
    effect->struct_size = sizeof(SturdyGamepadTriggerEffect);
    effect->kind = STURDY_GAMEPAD_TRIGGER_EFFECT_OFF;
    effect->end_position = 1.0f;
    effect->strength = 1.0f;
    effect->snap_strength = 1.0f;
    effect->amplitude = 1.0f;
    effect->frequency = 40.0f;
    effect->period = 0.05f;
    effect->first_foot = 0.2f;
    effect->second_foot = 0.6f;
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_trigger_effect(uint32_t id, SturdyGamepadTriggerSide side, const SturdyGamepadTriggerEffect *effect,
                                                             SturdyGamepadTriggerOutcome *out_outcome) {
    return guarded([&]() -> SturdyResult {
        if (effect == nullptr || !effect_ok(*effect) || static_cast<uint32_t>(side) > 1u) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a valid trigger effect (struct_size set, known kind) and side are required");
        }
        const auto outcome = G::set_trigger_effect(id, side == STURDY_GAMEPAD_TRIGGER_LEFT ? G::TriggerSide::Left : G::TriggerSide::Right, to_effect(*effect));
        if (!outcome) {
            return translate(outcome.error());
        }
        if (out_outcome != nullptr) {
            *out_outcome = static_cast<SturdyGamepadTriggerOutcome>(static_cast<uint32_t>(*outcome));
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_trigger_sample(const SturdyGamepadTriggerEffect *effect, float pull, float time_seconds,
                                                          SturdyGamepadTriggerSample *out_sample) {
    return guarded([&]() -> SturdyResult {
        if (effect == nullptr || !effect_ok(*effect)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a valid trigger effect is required");
        }
        if (const SturdyResult checked = need_out(out_sample); checked != STURDY_OK) {
            return checked;
        }
        const G::TriggerSample sample = G::sample_trigger_effect(to_effect(*effect), pull, time_seconds);
        out_sample->resistance = sample.resistance;
        out_sample->vibration = sample.vibration;
        out_sample->vibration_hz = sample.vibration_hz;
        out_sample->past_break = flag(sample.past_break);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_touchpad(uint32_t id, uint32_t touchpad, SturdyGamepadTouchFinger *fingers, uint32_t capacity,
                                                   uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_count); checked != STURDY_OK) {
            return checked;
        }
        const auto list = G::touchpad(id, touchpad);
        if (!list) {
            return translate(list.error());
        }
        *out_count = static_cast<uint32_t>(list->size());
        for (uint32_t i = 0; i < capacity && i < list->size() && fingers != nullptr; ++i) {
            fingers[i] = SturdyGamepadTouchFinger{flag((*list)[i].down), (*list)[i].x, (*list)[i].y, (*list)[i].pressure};
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_lightbar(uint32_t id, uint8_t red, uint8_t green, uint8_t blue) {
    return guarded([&]() -> SturdyResult { return from_status(G::set_lightbar(id, red, green, blue)); });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_player_lights(uint32_t id, uint8_t player_lights) {
    return guarded([&]() -> SturdyResult { return from_status(G::set_player_lights(id, player_lights)); });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_mic_light(uint32_t id, uint8_t mode) {
    return guarded([&]() -> SturdyResult { return from_status(G::set_mic_light(id, mode)); });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_lighting_groups(uint32_t id, uint32_t *out_groups) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_groups); checked != STURDY_OK) {
            return checked;
        }
        const auto groups = G::lighting_groups(id);
        if (!groups) {
            return translate(groups.error());
        }
        *out_groups = *groups;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_lighting(uint32_t id, uint32_t groups, uint8_t red, uint8_t green, uint8_t blue) {
    return guarded([&]() -> SturdyResult { return from_status(G::set_lighting(id, groups, red, green, blue)); });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_reset_lighting(uint32_t id) {
    return guarded([&]() -> SturdyResult { return from_status(G::reset_lighting(id)); });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_device_class(uint32_t id, SturdyGamepadDeviceClass *out_class) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_class); checked != STURDY_OK) {
            return checked;
        }
        const auto devices = G::list();
        if (!devices) {
            return translate(devices.error());
        }
        for (const G::Info &info : *devices) {
            if (info.id == id) {
                *out_class = static_cast<SturdyGamepadDeviceClass>(static_cast<uint32_t>(info.device_class));
                return STURDY_OK;
            }
        }
        return set_error(STURDY_ERROR_NOT_AVAILABLE, "no such gamepad is connected");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_play_haptic(uint32_t id, SturdyGamepadHapticMotor motor, float amplitude, float frequency_hz, uint32_t duration_ms,
                                                       SturdyGamepadHapticOutcome *out_outcome) {
    return guarded([&]() -> SturdyResult {
        if (static_cast<uint32_t>(motor) > static_cast<uint32_t>(STURDY_GAMEPAD_HAPTIC_RIGHT_TRIGGER)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown haptic motor");
        }
        const auto outcome = G::play_haptic(id, static_cast<G::HapticMotor>(static_cast<uint32_t>(motor)), amplitude, frequency_hz, duration_ms);
        if (!outcome) {
            return translate(outcome.error());
        }
        if (out_outcome != nullptr) {
            *out_outcome = static_cast<SturdyGamepadHapticOutcome>(static_cast<uint32_t>(*outcome));
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_stop_haptics(uint32_t id) {
    return guarded([&]() -> SturdyResult {
        G::stop_haptics(id);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_button_label(SturdyGamepadKind kind, SturdyGamepadButton button, SturdyGamepadLabel *out_label) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_label); checked != STURDY_OK) {
            return checked;
        }
        if (!kind_ok(kind) || static_cast<uint32_t>(button) >= static_cast<uint32_t>(G::Button::Count)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown pad kind or button");
        }
        *out_label = static_cast<SturdyGamepadLabel>(static_cast<uint32_t>(G::button_label(device_kind(kind), static_cast<G::Button>(button))));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_button_name(SturdyGamepadKind kind, SturdyGamepadButton button, char *buffer, size_t capacity,
                                                      size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!kind_ok(kind) || static_cast<uint32_t>(button) >= static_cast<uint32_t>(G::Button::Count)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown pad kind or button");
        }
        return copy_string_out(G::button_name(device_kind(kind), static_cast<G::Button>(button)), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_axis_name(SturdyGamepadKind kind, SturdyGamepadAxis axis, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!kind_ok(kind) || static_cast<uint32_t>(axis) >= static_cast<uint32_t>(G::Axis::Count)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown pad kind or axis");
        }
        return copy_string_out(G::axis_name(device_kind(kind), static_cast<G::Axis>(axis)), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_sensor_rate(uint32_t id, SturdyGamepadSensor sensor, float *out_hz) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_hz); checked != STURDY_OK) {
            return checked;
        }
        if (static_cast<uint32_t>(sensor) > static_cast<uint32_t>(STURDY_GAMEPAD_SENSOR_GYROSCOPE)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown sensor");
        }
        *out_hz = G::sensor_rate(id, sensor == STURDY_GAMEPAD_SENSOR_ACCELEROMETER ? G::SensorKind::Accelerometer : G::SensorKind::Gyroscope);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_mapping(uint32_t id, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const auto mapping = G::mapping(id);
        return mapping ? copy_string_out(mapping->text, buffer, capacity, out_length) : translate(mapping.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_guid(uint32_t id, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const auto mapping = G::mapping(id);
        return mapping ? copy_string_out(mapping->guid, buffer, capacity, out_length) : translate(mapping.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_mapping(uint32_t id, const char *mapping) {
    return guarded([&]() -> SturdyResult {
        if (mapping == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "mapping must not be null (pass an empty string to reset)");
        }
        return from_status(G::set_mapping(id, mapping));
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_add_mappings(const char *database_text, uint32_t *out_added) {
    return guarded([&]() -> SturdyResult {
        if (database_text == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "database_text must not be null");
        }
        const auto added = G::add_mappings(database_text);
        if (!added) {
            return translate(added.error());
        }
        if (out_added != nullptr) {
            *out_added = *added;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_send_raw_effect(uint32_t id, const void *data, size_t size) {
    return guarded([&]() -> SturdyResult {
        if (data == nullptr || size == 0 || size > 4096) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "data must be non-null and 1..4096 bytes");
        }
        return from_status(G::send_raw_effect(id, data, size));
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_set_gamepad_motion_enabled(SturdyEngine engine, SturdyBool enabled) {
    return guarded([&]() -> SturdyResult {
        return with_engine_input(engine, [&](SFT::Engine::InputState &input) {
            input.set_gamepad_motion_enabled(enabled != STURDY_FALSE);
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_set_steam_input_enabled(SturdyEngine engine, SturdyBool enabled, SturdyBool *out_available) {
    return guarded([&]() -> SturdyResult {
        return with_engine_input(engine, [&](SFT::Engine::InputState &input) {
            const bool available = input.set_steam_input_enabled(enabled != STURDY_FALSE);
            if (out_available != nullptr) {
                *out_available = flag(available);
            }
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_gamepad_get_ex(SturdyEngine engine, uint32_t index, SturdyGamepadFrameEx *out_frame) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_frame); checked != STURDY_OK) {
            return checked;
        }
        return with_engine_input(engine, [&](SFT::Engine::InputState &input) {
            if (index >= input.gamepads().size()) {
                return set_error(STURDY_ERROR_OUT_OF_RANGE, "gamepad index is out of range");
            }
            const auto &frame = input.gamepads()[index];
            *out_frame = SturdyGamepadFrameEx{};
            out_frame->struct_size = sizeof(SturdyGamepadFrameEx);
            out_frame->base.id = frame.id;
            out_frame->base.buttons = frame.state.buttons;
            out_frame->base.pressed_this_tick = frame.pressed_this_tick;
            out_frame->base.released_this_tick = frame.released_this_tick;
            std::copy(frame.state.axes.begin(), frame.state.axes.end(), out_frame->base.axes);
            out_frame->family = static_cast<SturdyGamepadFamily>(static_cast<uint32_t>(frame.capabilities.family));
            out_frame->has_motion = flag(frame.has_motion);
            out_frame->touch_count = static_cast<uint32_t>(std::min<size_t>(frame.touch.size(), 2));
            for (uint32_t i = 0; i < out_frame->touch_count; ++i) {
                out_frame->touch[i] = SturdyGamepadTouchFinger{flag(frame.touch[i].down), frame.touch[i].x, frame.touch[i].y, frame.touch[i].pressure};
            }
            for (int i = 0; i < 3; ++i) {
                out_frame->gyro[i] = frame.gyro[i];
                out_frame->accel[i] = frame.accel[i];
            }
            out_frame->orientation[0] = frame.orientation.x;
            out_frame->orientation[1] = frame.orientation.y;
            out_frame->orientation[2] = frame.orientation.z;
            out_frame->orientation[3] = frame.orientation.w;
            out_frame->aim[0] = frame.aim.x;
            out_frame->aim[1] = frame.aim.y;
            return STURDY_OK;
        });
    });
}

// -- Steam Input --

SturdyResult STURDY_ABI_CALL sturdy_steam_input_controller_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_count); checked != STURDY_OK) {
            return checked;
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        *out_count = static_cast<uint32_t>(Steam::controllers().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_controller_get(uint32_t index, SturdySteamController *out_controller) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_controller); checked != STURDY_OK) {
            return checked;
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        const auto list = Steam::controllers();
        if (index >= list.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "Steam controller index is out of range");
        }
        *out_controller = SturdySteamController{list[index].handle, static_cast<uint32_t>(list[index].type), list[index].gamepad_index};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_action_set(const char *name, uint64_t *out_handle) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_handle == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and out_handle must not be null");
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        *out_handle = Steam::action_set(name);
        return *out_handle != 0 ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "Steam does not know that action set");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_digital_action(const char *name, uint64_t *out_handle) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_handle == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and out_handle must not be null");
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        *out_handle = Steam::digital_action(name);
        return *out_handle != 0 ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "Steam does not know that action");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_analog_action(const char *name, uint64_t *out_handle) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_handle == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and out_handle must not be null");
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        *out_handle = Steam::analog_action(name);
        return *out_handle != 0 ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "Steam does not know that action");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_activate_action_set(uint64_t controller, uint64_t action_set) {
    return guarded([&]() -> SturdyResult {
        if (!Steam::available()) {
            return steam_missing();
        }
        Steam::activate_action_set(controller, action_set);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_set_action_set_layer(uint64_t controller, uint64_t layer, SturdyBool active) {
    return guarded([&]() -> SturdyResult {
        if (!Steam::available()) {
            return steam_missing();
        }
        if (active != STURDY_FALSE) {
            Steam::activate_action_set_layer(controller, layer);
        } else {
            Steam::deactivate_action_set_layer(controller, layer);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_read_digital(uint64_t controller, uint64_t action, SturdyBool *out_active, SturdyBool *out_pressed) {
    return guarded([&]() -> SturdyResult {
        if (out_active == nullptr || out_pressed == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointers must not be null");
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        const Steam::DigitalAction data = Steam::read_digital(controller, action);
        *out_active = flag(data.active);
        *out_pressed = flag(data.pressed);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_read_analog(uint64_t controller, uint64_t action, SturdyBool *out_active, float *out_x, float *out_y) {
    return guarded([&]() -> SturdyResult {
        if (out_active == nullptr || out_x == nullptr || out_y == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointers must not be null");
        }
        if (!Steam::available()) {
            return steam_missing();
        }
        const Steam::AnalogAction data = Steam::read_analog(controller, action);
        *out_active = flag(data.active);
        *out_x = data.x;
        *out_y = data.y;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_action_origins(uint64_t controller, uint64_t action_set, uint64_t action, SturdyBool analog, char *buffer,
                                                              size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!Steam::available()) {
            return steam_missing();
        }
        std::string joined;
        for (const std::string &name : Steam::action_origin_names(controller, action_set, action, analog != STURDY_FALSE)) {
            joined += joined.empty() ? "" : "\n";
            joined += name;
        }
        return copy_string_out(joined, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_action_glyph(uint64_t controller, uint64_t action_set, uint64_t action, SturdyBool analog, SturdyBool large,
                                                           char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!Steam::available()) {
            return steam_missing();
        }
        return copy_string_out(Steam::action_glyph_path(controller, action_set, action, analog != STURDY_FALSE, large != STURDY_FALSE), buffer, capacity,
                               out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_steam_input_show_binding_panel(uint64_t controller) {
    return guarded([&]() -> SturdyResult {
        if (!Steam::available()) {
            return steam_missing();
        }
        return Steam::show_binding_panel(controller) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "Steam could not show the binding panel");
    });
}

// -- Input actions --

void STURDY_ABI_CALL sturdy_input_binding_init(SturdyInputBinding *binding) {
    if (binding == nullptr) {
        return;
    }
    *binding = SturdyInputBinding{};
    binding->struct_size = sizeof(SturdyInputBinding);
    binding->control_kind = STURDY_INPUT_CONTROL_NONE;
    binding->range_min = -1.0f;
    binding->range_max = 1.0f;
    binding->scale = 1.0f;
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_create(SturdyInputActionMap *out_map) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_map); checked != STURDY_OK) {
            return checked;
        }
        return add_map(std::make_unique<A::ActionMap>(), out_map);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_create_standard(SturdyInputActionMap *out_map) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_map); checked != STURDY_OK) {
            return checked;
        }
        return add_map(std::make_unique<A::ActionMap>(A::ActionMap::standard_layout()), out_map);
    });
}

void STURDY_ABI_CALL sturdy_input_action_map_destroy(SturdyInputActionMap map) {
    (void)guarded([&]() -> SturdyResult {
        revoke_handle(map.token);
        auto reg = registry().lock();
        reg->maps.erase(map.token);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_define(SturdyInputActionMap map, const char *name, SturdyInputActionKind kind, float dead_zone,
                                                          float outer_zone, float curve, float press_threshold, float release_threshold) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || static_cast<uint32_t>(kind) > static_cast<uint32_t>(STURDY_INPUT_ACTION_AXIS_2D)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null and kind must be a SturdyInputActionKind");
        }
        return with_map(map, [&](A::ActionMap &actions) {
            A::Action action = A::Action::make(name, static_cast<A::Kind>(static_cast<uint32_t>(kind)));
            action.dead_zone = dead_zone;
            action.outer_zone = outer_zone;
            action.curve = curve;
            action.press_threshold = press_threshold;
            action.release_threshold = release_threshold;
            const auto defined = actions.define(std::move(action));
            return defined ? STURDY_OK : set_error(STURDY_ERROR_INVALID_ARGUMENT, defined.error().c_str());
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_bind(SturdyInputActionMap map, const char *action, const SturdyInputBinding *binding) {
    return guarded([&]() -> SturdyResult {
        if (action == nullptr || binding == nullptr || !binding_ok(*binding)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "action and a valid binding (struct_size set, known control kind) are required");
        }
        return with_map(map, [&](A::ActionMap &actions) {
            const A::Action *found = actions.find(action);
            if (found == nullptr) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such action");
            }
            const auto bound = found->kind == A::Kind::Axis2D ? actions.bind_axis(action, binding->axis != 0, to_binding(*binding))
                                                              : actions.bind(action, to_binding(*binding));
            return bound ? STURDY_OK : set_error(STURDY_ERROR_INVALID_ARGUMENT, bound.error().c_str());
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_clear_bindings(SturdyInputActionMap map, const char *action) {
    return guarded([&]() -> SturdyResult {
        if (action == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "action must not be null");
        }
        return with_map(map, [&](A::ActionMap &actions) {
            actions.clear_bindings(action);
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_update(SturdyInputActionMap map, SturdyEngine engine, float delta_seconds) {
    return guarded([&]() -> SturdyResult {
        return with_engine_input(engine, [&](SFT::Engine::InputState &input) {
            return with_map(map, [&](A::ActionMap &actions) {
                actions.update(input, delta_seconds);
                return STURDY_OK;
            });
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_state(SturdyInputActionMap map, const char *action, SturdyInputActionState *out_state) {
    return guarded([&]() -> SturdyResult {
        if (action == nullptr || out_state == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "action and out_state must not be null");
        }
        return with_map(map, [&](A::ActionMap &actions) {
            if (actions.find(action) == nullptr) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such action");
            }
            const A::ActionState state = actions.state(action);
            *out_state = SturdyInputActionState{flag(state.down), flag(state.just_pressed), flag(state.just_released), state.value, state.x, state.y,
                                                actions.held_seconds(action), actions.last_device(action)};
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_begin_capture(SturdyInputActionMap map, float threshold) {
    return guarded([&]() -> SturdyResult {
        return with_map(map, [&](A::ActionMap &actions) {
            actions.begin_capture(threshold > 0.0f ? threshold : 0.6f);
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_poll_capture(SturdyInputActionMap map, SturdyEngine engine, SturdyBool *out_found,
                                                                SturdyInputBinding *out_binding, SturdyGamepadKind *out_device_kind) {
    return guarded([&]() -> SturdyResult {
        if (out_found == nullptr || out_binding == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_found and out_binding must not be null");
        }
        return with_engine_input(engine, [&](SFT::Engine::InputState &input) {
            return with_map(map, [&](A::ActionMap &actions) {
                const std::vector<A::DeviceSnapshot> devices = A::snapshot(input, true);
                const auto captured = actions.poll_capture(devices);
                *out_found = flag(captured.has_value());
                if (captured) {
                    from_control(captured->control, out_binding);
                    out_binding->device = 0;
                    if (out_device_kind != nullptr) {
                        *out_device_kind = static_cast<SturdyGamepadKind>(static_cast<uint32_t>(captured->device_kind));
                    }
                }
                return STURDY_OK;
            });
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_binding_describe(const SturdyInputBinding *binding, SturdyGamepadKind kind, char *buffer, size_t capacity,
                                                         size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (binding == nullptr || !binding_ok(*binding) || !kind_ok(kind)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a valid binding and pad kind are required");
        }
        return copy_string_out(A::ActionMap::describe(to_binding(*binding).control, device_kind(kind)), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_save(SturdyInputActionMap map, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        return with_map(map, [&](A::ActionMap &actions) { return copy_string_out(actions.to_text(), buffer, capacity, out_length); });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_action_map_load(SturdyInputActionMap map, const char *text, uint32_t *out_bad_lines) {
    return guarded([&]() -> SturdyResult {
        if (text == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "text must not be null");
        }
        return with_map(map, [&](A::ActionMap &actions) {
            const auto bad = actions.from_text(text);
            if (out_bad_lines != nullptr) {
                *out_bad_lines = static_cast<uint32_t>(bad);
            }
            return STURDY_OK;
        });
    });
}

} // extern "C"
