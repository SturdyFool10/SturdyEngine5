/// C ABI implementation of controller identity (brand and glyph set), the input hardware inventory, key names, what the player used last, and
/// touch gestures (`WindowManager/ControllerIdentity.hpp`, `WindowManager/InputDevices.hpp`, `Engine/TouchGestures.hpp`).

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>

#include <Engine/Engine.hpp>
#include <WindowManager/ControllerIdentity.hpp>
#include <WindowManager/InputDevices.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace G = SFT::WindowManager::Gamepads;
    namespace D = SFT::WindowManager::InputDevices;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyBool flag(bool value) noexcept { return value ? STURDY_TRUE : STURDY_FALSE; }

    [[nodiscard]] SturdyResult need_out(const void *pointer) noexcept {
        return pointer == nullptr ? set_error(STURDY_ERROR_INVALID_ARGUMENT, "pointer argument must not be null") : STURDY_OK;
    }

    template <std::size_t N>
    void copy_fixed(char (&destination)[N], std::string_view text) noexcept {
        const std::size_t count = std::min(text.size(), N - 1);
        std::memcpy(destination, text.data(), count);
        destination[count] = '\0';
    }

    void fill(const G::Identity &in, SturdyGamepadIdentity *out) noexcept {
        *out = SturdyGamepadIdentity{};
        out->struct_size = sizeof(SturdyGamepadIdentity);
        out->brand = static_cast<SturdyControllerBrand>(static_cast<uint32_t>(in.brand));
        out->glyphs = static_cast<SturdyGlyphSet>(static_cast<uint32_t>(in.glyphs));
        out->family = static_cast<SturdyGamepadFamily>(static_cast<uint32_t>(in.family));
        out->layout = static_cast<SturdyFaceLayout>(static_cast<uint32_t>(in.layout));
        out->confidence = static_cast<SturdyIdentityConfidence>(static_cast<uint32_t>(in.confidence));
        out->vendor = in.vendor;
        out->product = in.product;
        out->emulates = flag(in.emulates);
        copy_fixed(out->brand_name, in.brand_name);
        copy_fixed(out->model, in.model);
        copy_fixed(out->reason, in.reason);
    }

    [[nodiscard]] bool glyph_ok(SturdyGlyphSet glyphs) noexcept {
        return static_cast<uint32_t>(glyphs) <= static_cast<uint32_t>(STURDY_GLYPH_SET_LUNA);
    }

    template <typename Fn>
    [[nodiscard]] SturdyResult with_input(SturdyEngine engine, Fn &&fn) noexcept {
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult status = SFT::Ffi::resolve_engine(engine, &resolved); status != STURDY_OK) {
            return status;
        }
        return fn(resolved->input_state());
    }

    [[nodiscard]] SturdyTouchSurface surface_of(SFT::WindowManager::TouchSurface surface) noexcept {
        return static_cast<SturdyTouchSurface>(static_cast<uint32_t>(surface));
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_gamepad_identity(uint32_t id, SturdyGamepadIdentity *out_identity) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_identity); checked != STURDY_OK) {
            return checked;
        }
        const auto devices = G::list();
        if (!devices) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, std::string{devices.error().message}.c_str());
        }
        for (const G::Info &info : *devices) {
            if (info.id == id) {
                fill(G::identify(info.vendor, info.product, info.name, info.kind), out_identity);
                return STURDY_OK;
            }
        }
        return set_error(STURDY_ERROR_NOT_AVAILABLE, "no such gamepad is connected");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_identify(uint16_t vendor, uint16_t product, const char *name, SturdyGamepadKind kind,
                                                   SturdyGamepadIdentity *out_identity) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_identity); checked != STURDY_OK) {
            return checked;
        }
        if (static_cast<uint32_t>(kind) > static_cast<uint32_t>(STURDY_GAMEPAD_KIND_STEAM)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown pad kind");
        }
        fill(G::identify(vendor, product, name != nullptr ? name : "", static_cast<G::DeviceKind>(static_cast<uint32_t>(kind))), out_identity);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_glyph_button_id(SturdyGlyphSet glyphs, SturdyGamepadButton button, char *buffer, size_t capacity,
                                                          size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!glyph_ok(glyphs) || static_cast<uint32_t>(button) >= static_cast<uint32_t>(G::Button::Count)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown glyph set or button");
        }
        return copy_string_out(G::glyph_id(static_cast<G::GlyphSet>(static_cast<uint32_t>(glyphs)), static_cast<G::Button>(button)), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_glyph_axis_id(SturdyGlyphSet glyphs, SturdyGamepadAxis axis, char *buffer, size_t capacity,
                                                        size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!glyph_ok(glyphs) || static_cast<uint32_t>(axis) >= static_cast<uint32_t>(G::Axis::Count)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown glyph set or axis");
        }
        return copy_string_out(G::glyph_id(static_cast<G::GlyphSet>(static_cast<uint32_t>(glyphs)), static_cast<G::Axis>(axis)), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gamepad_glyph_set_name(SturdyGlyphSet glyphs, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (!glyph_ok(glyphs)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown glyph set");
        }
        return copy_string_out(G::glyph_set_name(static_cast<G::GlyphSet>(static_cast<uint32_t>(glyphs))), buffer, capacity, out_length);
    });
}

// -- Hardware --

SturdyResult STURDY_ABI_CALL sturdy_input_hardware_query(SturdyInputHardware *out_hardware) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_hardware); checked != STURDY_OK) {
            return checked;
        }
        const D::Inventory inventory = D::query();
        *out_hardware = SturdyInputHardware{};
        out_hardware->struct_size = sizeof(SturdyInputHardware);
        out_hardware->keyboard_count = static_cast<uint32_t>(inventory.keyboards.size());
        out_hardware->mouse_count = static_cast<uint32_t>(inventory.mice.size());
        out_hardware->touch_device_count = static_cast<uint32_t>(inventory.touch_devices.size());
        out_hardware->gamepad_count = static_cast<uint32_t>(inventory.gamepads.size());
        out_hardware->has_keyboard = flag(inventory.has_keyboard);
        out_hardware->has_mouse = flag(inventory.has_mouse);
        out_hardware->has_touchscreen = flag(inventory.has_touchscreen);
        out_hardware->has_trackpad = flag(inventory.has_trackpad);
        out_hardware->has_gamepad = flag(inventory.has_gamepad);
        out_hardware->has_motion_gamepad = flag(inventory.has_motion_gamepad);
        out_hardware->has_screen_keyboard = flag(inventory.has_screen_keyboard);
        out_hardware->windowing_ready = flag(inventory.windowing_ready);
        out_hardware->scheme = static_cast<SturdyInputScheme>(static_cast<uint32_t>(inventory.scheme));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_keyboard_get(uint32_t index, SturdyInputKeyboardInfo *out_keyboard) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_keyboard); checked != STURDY_OK) {
            return checked;
        }
        const auto list = D::keyboards();
        if (index >= list.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "keyboard index is out of range");
        }
        *out_keyboard = SturdyInputKeyboardInfo{};
        out_keyboard->id = list[index].id;
        copy_fixed(out_keyboard->name, list[index].name);
        out_keyboard->source = static_cast<SturdyInputSource>(static_cast<uint32_t>(list[index].source));
        out_keyboard->key_count = list[index].key_count;
        out_keyboard->function_key_count = list[index].function_key_count;
        out_keyboard->max_simultaneous_keys = list[index].max_simultaneous_keys;
        out_keyboard->layout_kind = list[index].layout_kind;
        out_keyboard->vendor = list[index].vendor;
        out_keyboard->product = list[index].product;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_mouse_get(uint32_t index, SturdyInputMouseInfo *out_mouse) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_mouse); checked != STURDY_OK) {
            return checked;
        }
        const auto list = D::mice();
        if (index >= list.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "mouse index is out of range");
        }
        *out_mouse = SturdyInputMouseInfo{};
        out_mouse->id = list[index].id;
        copy_fixed(out_mouse->name, list[index].name);
        out_mouse->source = static_cast<SturdyInputSource>(static_cast<uint32_t>(list[index].source));
        out_mouse->button_count = list[index].button_count;
        out_mouse->sample_rate_hz = list[index].sample_rate_hz;
        out_mouse->has_wheel_x = flag(list[index].has_wheel_x);
        out_mouse->has_wheel_y = flag(list[index].has_wheel_y);
        out_mouse->vendor = list[index].vendor;
        out_mouse->product = list[index].product;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_touch_device_get(uint32_t index, SturdyInputTouchDeviceInfo *out_device) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_device); checked != STURDY_OK) {
            return checked;
        }
        const auto list = D::touch_devices();
        if (index >= list.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "touch device index is out of range");
        }
        *out_device = SturdyInputTouchDeviceInfo{};
        out_device->id = list[index].id;
        out_device->surface = surface_of(list[index].surface);
        out_device->fingers = list[index].fingers;
        copy_fixed(out_device->name, list[index].name);
        out_device->source = static_cast<SturdyInputSource>(static_cast<uint32_t>(list[index].source));
        out_device->max_contacts = list[index].max_contacts;
        out_device->width = list[index].width;
        out_device->height = list[index].height;
        out_device->surface_index = list[index].surface_index;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_raw_keyboard_keys(uint32_t keyboard_id, SturdyRawKey *keys, uint32_t capacity, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_count); checked != STURDY_OK) {
            return checked;
        }
        const auto down = D::raw_keyboard_keys(keyboard_id);
        *out_count = static_cast<uint32_t>(down.size());
        for (uint32_t i = 0; i < capacity && i < down.size() && keys != nullptr; ++i) {
            keys[i] = SturdyRawKey{down[i].scan_code, down[i].code_point, down[i].virtual_key, flag(down[i].dead_key)};
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_raw_mouse_sample(uint32_t mouse_id, SturdyRawMouseSample *out_sample) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_sample); checked != STURDY_OK) {
            return checked;
        }
        const auto sample = D::raw_mouse_sample(mouse_id);
        if (!sample) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "not a GameInput mouse (raw readings need GameInput)");
        }
        *out_sample = SturdyRawMouseSample{sample->buttons, sample->delta_x, sample->delta_y, sample->wheel_x, sample->wheel_y};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_key_name(int32_t scancode, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult { return copy_string_out(D::key_name(scancode), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_input_physical_key_name(int32_t scancode, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult { return copy_string_out(D::physical_key_name(scancode), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_input_keycode_name(int32_t keycode, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult { return copy_string_out(D::keycode_name(keycode), buffer, capacity, out_length); });
}

// -- What the player is using, touches, gestures --

SturdyResult STURDY_ABI_CALL sturdy_input_last(SturdyEngine engine, SturdyInputLast *out_last) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_last); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            const auto &last = input.last_input();
            *out_last = SturdyInputLast{};
            out_last->struct_size = sizeof(SturdyInputLast);
            out_last->kind = static_cast<SturdyInputKind>(static_cast<uint32_t>(last.kind));
            out_last->device = last.device;
            out_last->serial = last.serial;
            out_last->changed_this_tick = flag(input.last_input_changed());
            out_last->mouse_origin = static_cast<SturdyMouseOrigin>(static_cast<uint32_t>(input.mouse_origin()));
            out_last->last_keyboard = input.last_keyboard();
            out_last->last_mouse = input.last_mouse();
            out_last->glyphs = static_cast<SturdyGlyphSet>(static_cast<uint32_t>(last.pad.glyphs));
            out_last->brand = static_cast<SturdyControllerBrand>(static_cast<uint32_t>(last.pad.brand));
            out_last->layout = static_cast<SturdyFaceLayout>(static_cast<uint32_t>(last.pad.layout));
            out_last->family = static_cast<SturdyGamepadFamily>(static_cast<uint32_t>(last.pad.family));
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_touch_get_ex(SturdyEngine engine, uint32_t index, SturdyTouchPointEx *out_point) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_point); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            if (index >= input.touches().size()) {
                return set_error(STURDY_ERROR_OUT_OF_RANGE, "touch index is out of range");
            }
            const auto &touch = input.touches()[index];
            *out_point = SturdyTouchPointEx{static_cast<uint64_t>(touch.window), touch.device, touch.finger, touch.x, touch.y, touch.dx, touch.dy,
                                            touch.pressure, flag(touch.down), flag(touch.just_pressed), flag(touch.just_released), flag(touch.cancelled),
                                            surface_of(touch.surface)};
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_modifiers(SturdyEngine engine, uint32_t *out_modifiers) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_modifiers); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            *out_modifiers = static_cast<uint32_t>(input.modifiers());
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_lock_keys(SturdyEngine engine, SturdyBool *out_caps_lock, SturdyBool *out_num_lock, SturdyBool *out_scroll_lock) {
    return guarded([&]() -> SturdyResult {
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            if (out_caps_lock != nullptr) {
                *out_caps_lock = flag(input.caps_lock());
            }
            if (out_num_lock != nullptr) {
                *out_num_lock = flag(input.num_lock());
            }
            if (out_scroll_lock != nullptr) {
                *out_scroll_lock = flag(input.scroll_lock());
            }
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_current_modifiers(uint32_t *out_modifiers) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_modifiers); checked != STURDY_OK) {
            return checked;
        }
        const auto live = D::current_modifiers();
        if (!live) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the window system has not been started, so it cannot be asked");
        }
        *out_modifiers = static_cast<uint32_t>(*live);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_key_event_count(SturdyEngine engine, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_count); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            *out_count = static_cast<uint32_t>(input.key_events().size());
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_key_event_get(SturdyEngine engine, uint32_t index, SturdyKeyEvent *out_event) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_event); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            if (index >= input.key_events().size()) {
                return set_error(STURDY_ERROR_OUT_OF_RANGE, "key event index is out of range");
            }
            const auto &event = input.key_events()[index];
            *out_event = SturdyKeyEvent{static_cast<int32_t>(event.key_code), event.key, event.scancode, event.modifiers, flag(event.pressed),
                                        flag(event.repeat), event.device, event.timestamp_ns};
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_key_state(SturdyEngine engine, int32_t key_code, SturdyBool *out_down, SturdyBool *out_just_pressed,
                                                  SturdyBool *out_just_released) {
    return guarded([&]() -> SturdyResult {
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            const auto key = static_cast<SFT::WindowManager::KeyboardKey>(key_code);
            if (out_down != nullptr) {
                *out_down = flag(input.key_down(key));
            }
            if (out_just_pressed != nullptr) {
                *out_just_pressed = flag(input.key_just_pressed(key));
            }
            if (out_just_released != nullptr) {
                *out_just_released = flag(input.key_just_released(key));
            }
            return STURDY_OK;
        });
    });
}

void STURDY_ABI_CALL sturdy_gesture_config_init(SturdyGestureConfig *config) {
    if (config == nullptr) {
        return;
    }
    const SFT::Engine::GestureConfig defaults;
    *config = SturdyGestureConfig{sizeof(SturdyGestureConfig), defaults.tap_max_distance, defaults.tap_max_seconds,   defaults.multi_tap_seconds,
                                  defaults.multi_tap_distance, defaults.long_press_seconds, defaults.pan_start_distance, defaults.swipe_min_speed,
                                  defaults.rotate_threshold};
}

SturdyResult STURDY_ABI_CALL sturdy_input_set_gesture_config(SturdyEngine engine, const SturdyGestureConfig *config) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr || config->struct_size < sizeof(SturdyGestureConfig)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "config must be set up by sturdy_gesture_config_init");
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            SFT::Engine::GestureConfig value;
            value.tap_max_distance = config->tap_max_distance;
            value.tap_max_seconds = config->tap_max_seconds;
            value.multi_tap_seconds = config->multi_tap_seconds;
            value.multi_tap_distance = config->multi_tap_distance;
            value.long_press_seconds = config->long_press_seconds;
            value.pan_start_distance = config->pan_start_distance;
            value.swipe_min_speed = config->swipe_min_speed;
            value.rotate_threshold = config->rotate_threshold;
            input.gesture_recognizer().set_config(value);
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_gesture_count(SturdyEngine engine, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_count); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            *out_count = static_cast<uint32_t>(input.gestures().size());
            return STURDY_OK;
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_gesture_get(SturdyEngine engine, uint32_t index, SturdyGesture *out_gesture) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult checked = need_out(out_gesture); checked != STURDY_OK) {
            return checked;
        }
        return with_input(engine, [&](SFT::Engine::InputState &input) {
            if (index >= input.gestures().size()) {
                return set_error(STURDY_ERROR_OUT_OF_RANGE, "gesture index is out of range");
            }
            const auto &g = input.gestures()[index];
            *out_gesture = SturdyGesture{static_cast<SturdyGestureKind>(static_cast<uint32_t>(g.kind)),
                                         g.x, g.y, g.dx, g.dy, g.vx, g.vy, g.scale, g.scale_delta, g.rotation, g.rotation_delta, g.taps, g.fingers};
            return STURDY_OK;
        });
    });
}

} // extern "C"
