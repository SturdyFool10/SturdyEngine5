/// C ABI implementation of the input event bus and controller navigation (`Engine/InputEvents.hpp`, `Engine/UiNavigation.hpp`).

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <Async/Mutex.hpp>
#include <Engine/Engine.hpp>
#include <Engine/InputEvents.hpp>
#include <Engine/ForeignUi.hpp>
#include <Engine/UiNavigation.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace E = SFT::Engine;
    using SFT::u32;
    using SFT::u64;
    using SFT::Ffi::guarded;
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;

    static_assert(static_cast<u32>(E::InputEventType::Count) == 82, "SturdyInputEventType must match E::InputEventType: update Sturdy.h when the engine's list changes");

    [[nodiscard]] SturdyBool flag(bool value) noexcept { return value ? STURDY_TRUE : STURDY_FALSE; }

    [[nodiscard]] SturdyResult invalid(const char *message) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, message); }

    template <class Body>
    [[nodiscard]] SturdyResult with_engine(SturdyEngine engine, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            E::Engine *resolved = nullptr;
            if (const SturdyResult status = resolve_engine(engine, &resolved); status != STURDY_OK) {
                return status;
            }
            return body(*resolved);
        });
    }

    [[nodiscard]] SturdyResult need(const void *pointer) noexcept {
        return pointer == nullptr ? invalid("pointer argument must not be null") : STURDY_OK;
    }

    [[nodiscard]] SturdyInputPose to_c(const E::SpatialPose &pose) noexcept {
        SturdyInputPose out{};
        out.position[0] = pose.position.x;
        out.position[1] = pose.position.y;
        out.position[2] = pose.position.z;
        out.orientation[0] = pose.orientation.x;
        out.orientation[1] = pose.orientation.y;
        out.orientation[2] = pose.orientation.z;
        out.orientation[3] = pose.orientation.w;
        out.linear_velocity[0] = pose.linear_velocity.x;
        out.linear_velocity[1] = pose.linear_velocity.y;
        out.linear_velocity[2] = pose.linear_velocity.z;
        out.angular_velocity[0] = pose.angular_velocity.x;
        out.angular_velocity[1] = pose.angular_velocity.y;
        out.angular_velocity[2] = pose.angular_velocity.z;
        out.position_valid = flag(pose.position_valid);
        out.orientation_valid = flag(pose.orientation_valid);
        out.tracked = flag(pose.tracked);
        out.confidence = pose.confidence;
        return out;
    }

    [[nodiscard]] E::SpatialPose from_c(const SturdyInputPose &pose) noexcept {
        E::SpatialPose out;
        out.position = {pose.position[0], pose.position[1], pose.position[2]};
        out.orientation = glm::quat{pose.orientation[3], pose.orientation[0], pose.orientation[1], pose.orientation[2]};
        out.linear_velocity = {pose.linear_velocity[0], pose.linear_velocity[1], pose.linear_velocity[2]};
        out.angular_velocity = {pose.angular_velocity[0], pose.angular_velocity[1], pose.angular_velocity[2]};
        out.position_valid = pose.position_valid != 0;
        out.orientation_valid = pose.orientation_valid != 0;
        out.tracked = pose.tracked != 0;
        out.confidence = pose.confidence;
        return out;
    }

    /// An engine event as the C struct. The struct points into `event` and into `joints`, which the caller keeps alive for the call.
    [[nodiscard]] SturdyInputEvent to_c(const E::InputEvent &event, std::vector<SturdyInputPose> &joints) {
        SturdyInputEvent out{};
        out.struct_size = sizeof(SturdyInputEvent);
        out.type = static_cast<SturdyInputEventType>(static_cast<u32>(event.type));
        out.trust = static_cast<SturdyInputTrust>(static_cast<u32>(event.trust));
        out.flags = (event.cancelled ? STURDY_INPUT_FLAG_CANCELLED : 0u) | (event.repeat ? STURDY_INPUT_FLAG_REPEAT : 0u) |
                    (event.derived ? STURDY_INPUT_FLAG_DERIVED : 0u) | (event.primary ? STURDY_INPUT_FLAG_PRIMARY : 0u) |
                    (event.has_ray ? STURDY_INPUT_FLAG_HAS_RAY : 0u);
        out.timestamp_ns = event.timestamp_ns;
        out.sequence = event.sequence;
        out.surface.id = static_cast<u64>(event.window);
        out.device_kind = static_cast<SturdyInputDeviceKind>(static_cast<u32>(event.device.kind));
        out.device_id = event.device.id;
        out.key = static_cast<int32_t>(event.key);
        out.scancode = event.scancode;
        out.modifiers = event.modifiers;
        out.text = event.text.empty() ? nullptr : event.text.c_str();
        out.composition_cursor = event.composition_cursor;
        out.composition_selection = event.composition_selection;
        out.pointer_id = event.pointer_id;
        out.pointer_type = static_cast<SturdyPointerType>(static_cast<u32>(event.pointer_type));
        out.button = static_cast<SturdyMouseButton>(static_cast<u32>(event.button));
        out.buttons = event.buttons;
        out.click_count = event.click_count;
        out.x = event.position.x;
        out.y = event.position.y;
        out.delta_x = event.delta.x;
        out.delta_y = event.delta.y;
        out.pressure = event.pressure;
        out.tilt_x = event.tilt.x;
        out.tilt_y = event.tilt.y;
        out.twist = event.twist;
        out.contact_width = event.contact_size.x;
        out.contact_height = event.contact_size.y;
        out.wheel_x = event.wheel.x;
        out.wheel_y = event.wheel.y;
        out.ray_origin[0] = event.ray_origin.x;
        out.ray_origin[1] = event.ray_origin.y;
        out.ray_origin[2] = event.ray_origin.z;
        out.ray_direction[0] = event.ray_direction.x;
        out.ray_direction[1] = event.ray_direction.y;
        out.ray_direction[2] = event.ray_direction.z;
        out.velocity_x = event.velocity.x;
        out.velocity_y = event.velocity.y;
        out.scale = event.scale;
        out.scale_delta = event.scale_delta;
        out.rotation = event.rotation;
        out.rotation_delta = event.rotation_delta;
        out.taps = event.taps;
        out.fingers = event.fingers;
        out.control = event.control;
        out.value = event.value;
        out.raw_value = event.raw_value;
        out.hand = event.hand;
        out.pose = to_c(event.pose);
        if (!event.joints.empty()) {
            joints.clear();
            joints.reserve(event.joints.size());
            for (const E::SpatialPose &joint : event.joints) joints.push_back(to_c(joint));
            out.joints = joints.data();
            out.joint_count = static_cast<u32>(joints.size());
        }
        out.window_width = event.window_size.x;
        out.window_height = event.window_size.y;
        out.custom_kind = event.custom_kind;
        out.payload = event.payload.get();
        out.target_owner = event.target_owner;
        return out;
    }

    /// The engine event for a caller's struct. Honors `struct_size` so a caller built against an older header leaves later fields out.
    [[nodiscard]] bool from_c(const SturdyInputEvent &in, E::InputEvent *out) {
        if (in.struct_size < offsetof(SturdyInputEvent, key)) return false;
        const u32 type = static_cast<u32>(in.type);
        if (type >= static_cast<u32>(E::InputEventType::Count)) return false;
        E::InputEvent event;
        event.type = static_cast<E::InputEventType>(type);
        event.trust = in.trust == STURDY_INPUT_TRUST_SYNTHETIC ? E::InputTrust::Synthetic : E::InputTrust::Hardware;
        event.cancelled = (in.flags & STURDY_INPUT_FLAG_CANCELLED) != 0;
        event.repeat = (in.flags & STURDY_INPUT_FLAG_REPEAT) != 0;
        event.primary = (in.flags & STURDY_INPUT_FLAG_PRIMARY) != 0;
        event.has_ray = (in.flags & STURDY_INPUT_FLAG_HAS_RAY) != 0;
        event.timestamp_ns = in.timestamp_ns;
        event.window = static_cast<SFT::WindowManager::WindowId>(in.surface.id);
        event.device = {static_cast<E::InputDeviceKind>(static_cast<u32>(in.device_kind)), in.device_id};
        event.key = static_cast<SFT::WindowManager::KeyboardKey>(in.key);
        event.scancode = in.scancode;
        event.modifiers = in.modifiers;
        if (in.text != nullptr) event.text = in.text;
        event.composition_cursor = in.composition_cursor;
        event.composition_selection = in.composition_selection;
        event.pointer_id = in.pointer_id;
        event.pointer_type = static_cast<E::PointerType>(static_cast<u32>(in.pointer_type));
        event.button = static_cast<SFT::WindowManager::MouseButton>(static_cast<u32>(in.button));
        event.buttons = in.buttons;
        event.click_count = static_cast<SFT::u8>(std::min<u32>(in.click_count, 255u));
        event.position = {in.x, in.y};
        event.delta = {in.delta_x, in.delta_y};
        event.pressure = in.pressure;
        event.tilt = {in.tilt_x, in.tilt_y};
        event.twist = in.twist;
        event.contact_size = {in.contact_width, in.contact_height};
        event.wheel = {in.wheel_x, in.wheel_y};
        event.ray_origin = {in.ray_origin[0], in.ray_origin[1], in.ray_origin[2]};
        event.ray_direction = {in.ray_direction[0], in.ray_direction[1], in.ray_direction[2]};
        event.velocity = {in.velocity_x, in.velocity_y};
        event.scale = in.scale;
        event.scale_delta = in.scale_delta;
        event.rotation = in.rotation;
        event.rotation_delta = in.rotation_delta;
        event.taps = in.taps;
        event.fingers = in.fingers;
        event.control = in.control;
        event.value = in.value;
        event.raw_value = in.raw_value;
        event.hand = static_cast<SFT::u8>(std::min<u32>(in.hand, 255u));
        event.pose = from_c(in.pose);
        if (in.joints != nullptr) {
            for (u32 i = 0; i < in.joint_count; ++i) event.joints.push_back(from_c(in.joints[i]));
        }
        event.custom_kind = in.custom_kind;
        if (in.payload != nullptr && in.payload_size != 0) {
            auto bytes = std::make_shared<std::vector<std::byte>>(in.payload_size);
            std::memcpy(bytes->data(), in.payload, in.payload_size);
            event.payload = std::shared_ptr<const void>(bytes, bytes->data());
        }
        event.window_size = {in.window_width, in.window_height};
        event.target_owner = in.target_owner;
        *out = std::move(event);
        return true;
    }

    /// Owns a foreign callback's user data: the release hook runs when the last copy of the engine-side std::function goes away.
    struct UserData {
        UserData(void *user_data, void(STURDY_ABI_CALL *release)(void *)) : user(user_data), release_user(release) {}
        UserData(const UserData &) = delete;
        UserData &operator=(const UserData &) = delete;
        ~UserData() {
            if (release_user != nullptr) release_user(user);
        }
        void *user;
        void(STURDY_ABI_CALL *release_user)(void *);
    };

    struct Navigation {
        std::unique_ptr<E::UiNavigation> navigation;
        E::Engine *engine = nullptr;
    };

    SFT::Async::Mutex<std::unordered_map<u64, Navigation>> &navigations() {
        static SFT::Async::Mutex<std::unordered_map<u64, Navigation>> table;
        return table;
    }

    template <class Body>
    [[nodiscard]] SturdyResult with_navigation(SturdyUiNavigation handle, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            void *pointer = nullptr;
            if (const SturdyResult status = resolve_handle(handle.token, HandleKind::UiNavigation, &pointer); status != STURDY_OK) {
                return status;
            }
            return body(*static_cast<E::UiNavigation *>(pointer));
        });
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_input_listener_add(SturdyEngine engine, const SturdyInputEventType *types, uint32_t type_count,
                                                       const SturdyInputListenerOptions *options, SturdyInputListenerFn listener, void *user,
                                                       void(STURDY_ABI_CALL *release_user)(void *user), uint64_t *out_listener) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (listener == nullptr || out_listener == nullptr) return invalid("listener and out_listener must not be null");
        if (type_count != 0 && types == nullptr) return invalid("types must not be null when type_count is nonzero");
        E::ListenerOptions opts;
        if (options != nullptr) {
            opts.priority = options->priority;
            opts.phase = options->capture_phase != 0 ? E::ListenPhase::Capture : E::ListenPhase::Bubble;
            opts.once = options->once != 0;
            opts.device_kind = static_cast<E::InputDeviceKind>(static_cast<u32>(options->device_kind));
            opts.device_id = options->device_id;
            if (options->surface.id != 0) opts.window = static_cast<SFT::WindowManager::WindowId>(options->surface.id);
            opts.hardware = options->ignore_hardware == 0;
            opts.synthetic = options->ignore_synthetic == 0;
            opts.context = E::ContextId{options->context};
            opts.owner = options->owner;
            opts.ignore_capture = options->ignore_capture != 0;
        }
        auto owner = std::make_shared<UserData>(user, release_user);
        E::InputCallback callback = [listener, owner](const E::InputEvent &event) {
            std::vector<SturdyInputPose> joints;
            const SturdyInputEvent c = to_c(event, joints);
            return listener(&c, owner->user) != 0 ? E::Propagation::Consume : E::Propagation::Continue;
        };
        E::InputEvents &bus = e.input_events();
        E::ListenerId id;
        if (type_count == 0) {
            id = bus.add_listener_all(std::move(callback), std::move(opts));
        } else {
            // One registration per type would give one id per type; the ABI's one id covers them all, so build the type set once.
            E::ListenerId first{};
            std::vector<E::InputEventType> list;
            for (u32 i = 0; i < type_count; ++i) {
                const u32 type = static_cast<u32>(types[i]);
                if (type >= static_cast<u32>(E::InputEventType::Count)) return invalid("unknown event type");
                list.push_back(static_cast<E::InputEventType>(type));
            }
            first = bus.add_listener_types(list, std::move(callback), std::move(opts));
            id = first;
        }
        *out_listener = id.value;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_listener_remove(SturdyEngine engine, uint64_t listener) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        return e.input_events().remove_listener(E::ListenerId{listener}) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "no such listener");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_owner_new(SturdyEngine engine, uint64_t *out_owner) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_owner); status != STURDY_OK) return status;
        *out_owner = e.input_events().new_owner();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_owner_remove(SturdyEngine engine, uint64_t owner) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.input_events().remove_owner(owner);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_context_create(SturdyEngine engine, const char *name, const SturdyInputContextOptions *options, uint32_t *out_context) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_context); status != STURDY_OK) return status;
        E::ContextOptions opts;
        if (options != nullptr) {
            opts.priority = options->priority;
            opts.modal = options->modal != 0;
            opts.active = options->active != 0;
        }
        *out_context = e.input_events().create_context(name != nullptr ? name : "", opts).value;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_context_set_active(SturdyEngine engine, uint32_t context, SturdyBool active) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.input_events().set_context_active(E::ContextId{context}, active != 0);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_context_destroy(SturdyEngine engine, uint32_t context) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.input_events().destroy_context(E::ContextId{context});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_pointer_capture(SturdyEngine engine, uint32_t pointer_id, uint64_t owner) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        return e.input_events().capture_pointer(pointer_id, owner) ? STURDY_OK
                                                                    : set_error(STURDY_ERROR_NOT_AVAILABLE, "the pointer is not active (no button down) or the owner is 0");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_pointer_release(SturdyEngine engine, uint32_t pointer_id, uint64_t owner) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        return e.input_events().release_pointer(pointer_id, owner) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the pointer is not captured by that owner");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_pointer_capture_owner(SturdyEngine engine, uint32_t pointer_id, uint64_t *out_owner) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_owner); status != STURDY_OK) return status;
        *out_owner = e.input_events().pointer_capture_owner(pointer_id);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_publish(SturdyEngine engine, const SturdyInputEvent *event) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(event); status != STURDY_OK) return status;
        E::InputEvent converted;
        if (!from_c(*event, &converted)) return invalid("unrecognized event type or struct_size too small");
        e.input_events().dispatch(std::move(converted));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_inject_event(SturdyEngine engine, const SturdyInputEvent *event) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(event); status != STURDY_OK) return status;
        E::InputEvent converted;
        if (!from_c(*event, &converted)) return invalid("unrecognized event type or struct_size too small");
        e.input_events().inject(std::move(converted));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_key_down(SturdyEngine engine, int32_t key, SturdyBool *out_down) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_down); status != STURDY_OK) return status;
        *out_down = flag(e.input_events().key_down(static_cast<SFT::WindowManager::KeyboardKey>(key)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_scancode_down(SturdyEngine engine, int32_t scancode, SturdyBool *out_down) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_down); status != STURDY_OK) return status;
        *out_down = flag(e.input_events().scancode_down(scancode));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_button_down(SturdyEngine engine, uint32_t controller, uint32_t button, SturdyBool *out_down) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_down); status != STURDY_OK) return status;
        *out_down = flag(e.input_events().controller_button_down(controller, button));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_button_pressed(SturdyEngine engine, uint32_t controller, uint32_t button, SturdyBool *out_pressed) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_pressed); status != STURDY_OK) return status;
        *out_pressed = flag(e.input_events().controller_button_pressed_this_frame(controller, button));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_button_released(SturdyEngine engine, uint32_t controller, uint32_t button, SturdyBool *out_released) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_released); status != STURDY_OK) return status;
        *out_released = flag(e.input_events().controller_button_released_this_frame(controller, button));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_axis(SturdyEngine engine, uint32_t controller, uint32_t axis, float *out_value) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_value); status != STURDY_OK) return status;
        *out_value = e.input_events().controller_axis(controller, axis);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_last_device(SturdyEngine engine, SturdyInputDeviceKind *out_kind, uint32_t *out_id) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        const E::InputDevice device = e.input_events().last_device();
        if (out_kind != nullptr) *out_kind = static_cast<SturdyInputDeviceKind>(static_cast<u32>(device.kind));
        if (out_id != nullptr) *out_id = device.id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_events_dispatched(SturdyEngine engine, uint64_t *out_count) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_count); status != STURDY_OK) return status;
        *out_count = e.input_events().events_dispatched();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_pointer(SturdyEngine engine, uint32_t pointer_id, SturdyInputPointerInfo *out_info) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_info); status != STURDY_OK) return status;
        const std::optional<E::PointerInfo> info = e.input_events().pointer(pointer_id);
        if (!info) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no such pointer");
        *out_info = SturdyInputPointerInfo{};
        out_info->struct_size = sizeof(SturdyInputPointerInfo);
        out_info->id = info->id;
        out_info->type = static_cast<SturdyPointerType>(static_cast<u32>(info->type));
        out_info->device_kind = static_cast<SturdyInputDeviceKind>(static_cast<u32>(info->device.kind));
        out_info->device_id = info->device.id;
        out_info->x = info->position.x;
        out_info->y = info->position.y;
        out_info->buttons = info->buttons;
        out_info->active = flag(info->active);
        out_info->primary = flag(info->primary);
        out_info->inside_window = flag(info->inside_window);
        out_info->pressure = info->pressure;
        out_info->capture_owner = info->capture_owner;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_input_state_pointer_ids(SturdyEngine engine, uint32_t *out_ids, uint32_t capacity, uint32_t *out_count) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        const std::vector<E::PointerInfo> pointers = e.input_events().pointers();
        if (out_count != nullptr) *out_count = static_cast<u32>(pointers.size());
        if (out_ids == nullptr) return STURDY_OK;
        for (u32 i = 0; i < pointers.size() && i < capacity; ++i) out_ids[i] = pointers[i].id;
        return pointers.size() > capacity ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "more pointers than capacity") : STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_create(SturdyEngine engine, const SturdyUiNavigationOptions *options, SturdyUiNavigation *out_navigation) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_navigation); status != STURDY_OK) return status;
        E::UiNavigationConfig config;
        std::shared_ptr<UserData> owner;
        if (options != nullptr) {
            config.enabled = options->enabled != 0;
            config.use_left_stick = options->use_left_stick != 0;
            if (options->stick_threshold > 0.0f) config.stick_threshold = options->stick_threshold;
            if (options->repeat_delay_seconds > 0.0f) config.repeat_delay_seconds = options->repeat_delay_seconds;
            if (options->repeat_interval_seconds > 0.0f) config.repeat_interval_seconds = options->repeat_interval_seconds;
            if (options->drag_speed > 0.0f) config.drag_speed = options->drag_speed;
            config.listener_priority = options->listener_priority;
            config.spatial.wrap = options->wrap != 0;
            if (options->cross_axis_weight > 0.0f) config.spatial.cross_axis_weight = options->cross_axis_weight;
            if (options->override_move != nullptr) {
                owner = std::make_shared<UserData>(options->user, options->release_user);
                const SturdyUiNavOverrideFn fn = options->override_move;
                config.spatial.override_move = [fn, owner](const SFT::UI::NavQuery &query) -> std::optional<SFT::UI::NavChoice> {
                    std::vector<SturdyUiNavTarget> targets;
                    targets.reserve(query.targets.size());
                    for (const SFT::UI::InteractionTarget &target : query.targets) {
                        targets.push_back(SturdyUiNavTarget{target.key, target.box.position.x, target.box.position.y, target.box.size.x, target.box.size.y});
                    }
                    SturdyUiNavQuery c{};
                    c.targets = targets.data();
                    c.target_count = static_cast<u32>(targets.size());
                    c.has_current = flag(query.current.has_value());
                    c.current = query.current.value_or(0u);
                    c.from_x = query.from.x;
                    c.from_y = query.from.y;
                    c.direction = static_cast<SturdyNavDirection>(static_cast<u32>(query.direction));
                    u32 key = 0;
                    switch (fn(&c, &key, owner->user)) {
                        case STURDY_UI_NAV_GOTO: return SFT::UI::NavChoice{key};
                        case STURDY_UI_NAV_STAY: return SFT::UI::NavChoice{};
                        default: return std::nullopt;
                    }
                };
            }
        }
        auto navigation = std::make_unique<E::UiNavigation>(e, E::navigation_surface(E::foreign_screen_ui(e)), std::move(config));
        E::UiNavigation *raw = navigation.get();
        const u64 token = mint_handle(HandleKind::UiNavigation, raw);
        navigations().lock()->emplace(token, Navigation{std::move(navigation), &e});
        out_navigation->token = token;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_get_scroll_settings(SturdyEngine engine, SturdyUiScrollSettings *out_settings) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_settings); status != STURDY_OK) return status;
        const SFT::UI::ScrollSettings &s = E::foreign_screen_ui(e).context().scroll_settings();
        *out_settings = SturdyUiScrollSettings{flag(s.click_and_drag_scroll), flag(s.smooth_scrolling), s.smoothing_rate, s.wheel_multiplier,
                                               flag(s.touch_drag_scroll), s.touch_slop, s.touch_hold_seconds};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_set_scroll_settings(SturdyEngine engine, const SturdyUiScrollSettings *settings) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(settings); status != STURDY_OK) return status;
        SFT::UI::ScrollSettings s{};
        s.click_and_drag_scroll = settings->click_and_drag_scroll != 0;
        s.smooth_scrolling = settings->smooth_scrolling != 0;
        s.smoothing_rate = settings->smoothing_rate;
        s.wheel_multiplier = settings->wheel_multiplier;
        s.touch_drag_scroll = settings->touch_drag_scroll != 0;
        s.touch_slop = settings->touch_slop;
        s.touch_hold_seconds = settings->touch_hold_seconds;
        E::foreign_screen_ui(e).context().set_scroll_settings(s);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_pointer_is_touch(SturdyEngine engine, SturdyBool *out_touch) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_touch); status != STURDY_OK) return status;
        *out_touch = flag(E::foreign_screen_ui(e).input().pointer().touch);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_touch_count(SturdyEngine engine, uint32_t *out_count) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_count); status != STURDY_OK) return status;
        *out_count = static_cast<uint32_t>(E::foreign_screen_ui(e).input().touches().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_touch_get(SturdyEngine engine, uint32_t index, SturdyUiTouch *out_touch) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_touch); status != STURDY_OK) return status;
        const auto &touches = E::foreign_screen_ui(e).input().touches();
        if (index >= touches.size()) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "touch index out of range");
        const auto &t = touches[index];
        *out_touch = SturdyUiTouch{t.id, t.position.x, t.position.y, t.delta.x, t.delta.y, t.pressure,
                                   flag(t.down), flag(t.pressed), flag(t.released), flag(t.cancelled)};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_gesture(SturdyEngine engine, SturdyUiGesture *out_gesture) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult status = need(out_gesture); status != STURDY_OK) return status;
        const auto &g = E::foreign_screen_ui(e).input().gesture();
        *out_gesture = SturdyUiGesture{g.pinch_scale_delta, g.pinch_scale, g.rotation_delta, g.pan_delta.x, g.pan_delta.y,
                                       g.swipe_velocity.x, g.swipe_velocity.y, g.taps, flag(g.long_press), flag(g.two_finger_tap),
                                       g.center.x, g.center.y, g.fingers};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_destroy(SturdyUiNavigation navigation) {
    return guarded([&]() -> SturdyResult {
        void *pointer = nullptr;
        if (const SturdyResult status = resolve_handle(navigation.token, HandleKind::UiNavigation, &pointer); status != STURDY_OK) return status;
        revoke_handle(navigation.token);
        Navigation removed;
        {
            auto table = navigations().lock();
            const auto found = table->find(navigation.token);
            if (found == table->end()) return STURDY_OK;
            removed = std::move(found->second);
            table->erase(found);
        }
        return STURDY_OK; // `removed` goes here: the navigation unregisters its listeners and system
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_set_enabled(SturdyUiNavigation navigation, SturdyBool enabled) {
    return with_navigation(navigation, [&](E::UiNavigation &nav) -> SturdyResult {
        nav.set_enabled(enabled != 0);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_move(SturdyUiNavigation navigation, SturdyNavDirection direction, SturdyBool *out_moved) {
    return with_navigation(navigation, [&](E::UiNavigation &nav) -> SturdyResult {
        if (static_cast<u32>(direction) > static_cast<u32>(STURDY_NAV_RIGHT)) return invalid("unknown direction");
        const bool moved = nav.move(static_cast<SFT::UI::NavDirection>(static_cast<u32>(direction)));
        if (out_moved != nullptr) *out_moved = flag(moved);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_activate(SturdyUiNavigation navigation, SturdyBool down) {
    return with_navigation(navigation, [&](E::UiNavigation &nav) -> SturdyResult {
        nav.activate(down != 0);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_current(SturdyUiNavigation navigation, SturdyBool *out_has_current, uint32_t *out_key) {
    return with_navigation(navigation, [&](E::UiNavigation &nav) -> SturdyResult {
        const std::optional<u32> current = nav.current();
        if (out_has_current != nullptr) *out_has_current = flag(current.has_value());
        if (out_key != nullptr) *out_key = current.value_or(0u);
        return STURDY_OK;
    });
}

} // extern "C"
