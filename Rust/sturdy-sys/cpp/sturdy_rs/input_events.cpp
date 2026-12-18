#include "sturdy_rs/input_events.hpp"

#include <atomic>
#include <cstring>
#include <vector>
#include <memory>
#include <unordered_map>

#include <Async/Mutex.hpp>
#include <Engine/Engine.hpp>
#include <Engine/ForeignUi.hpp>
#include <Engine/InputEvents.hpp>
#include <Engine/UiNavigation.hpp>

// The cxx-generated declarations of the bridge structs and the Rust callbacks.
#include "sturdy_rs/input_events_bridge.h"

namespace sturdy_rs::input_events {
    namespace {

        namespace E = SFT::Engine;

        PoseBridge to_bridge(const E::SpatialPose &pose) {
            PoseBridge out{};
            out.position = {pose.position.x, pose.position.y, pose.position.z};
            out.orientation = {pose.orientation.x, pose.orientation.y, pose.orientation.z, pose.orientation.w};
            out.linear_velocity = {pose.linear_velocity.x, pose.linear_velocity.y, pose.linear_velocity.z};
            out.angular_velocity = {pose.angular_velocity.x, pose.angular_velocity.y, pose.angular_velocity.z};
            out.position_valid = pose.position_valid;
            out.orientation_valid = pose.orientation_valid;
            out.tracked = pose.tracked;
            out.confidence = pose.confidence;
            return out;
        }

        E::SpatialPose from_bridge(const PoseBridge &pose) {
            E::SpatialPose out;
            out.position = {pose.position[0], pose.position[1], pose.position[2]};
            out.orientation = glm::quat{pose.orientation[3], pose.orientation[0], pose.orientation[1], pose.orientation[2]};
            out.linear_velocity = {pose.linear_velocity[0], pose.linear_velocity[1], pose.linear_velocity[2]};
            out.angular_velocity = {pose.angular_velocity[0], pose.angular_velocity[1], pose.angular_velocity[2]};
            out.position_valid = pose.position_valid;
            out.orientation_valid = pose.orientation_valid;
            out.tracked = pose.tracked;
            out.confidence = pose.confidence;
            return out;
        }

        InputEventBridge to_bridge(const E::InputEvent &event) {
            InputEventBridge out{};
            out.kind = static_cast<std::uint16_t>(event.type);
            out.trust = static_cast<std::uint8_t>(event.trust);
            out.cancelled = event.cancelled;
            out.repeat = event.repeat;
            out.derived = event.derived;
            out.primary = event.primary;
            out.has_ray = event.has_ray;
            out.timestamp_ns = event.timestamp_ns;
            out.sequence = event.sequence;
            out.window = static_cast<std::uint64_t>(event.window);
            out.device_kind = static_cast<std::uint8_t>(event.device.kind);
            out.device_id = event.device.id;
            out.key = static_cast<std::int32_t>(event.key);
            out.scancode = event.scancode;
            out.modifiers = event.modifiers;
            out.text = rust::String::lossy(event.text);
            out.composition_cursor = event.composition_cursor;
            out.composition_selection = event.composition_selection;
            out.pointer_id = event.pointer_id;
            out.pointer_type = static_cast<std::uint8_t>(event.pointer_type);
            out.button = static_cast<std::uint8_t>(event.button);
            out.buttons = event.buttons;
            out.click_count = event.click_count;
            out.position = {event.position.x, event.position.y};
            out.delta = {event.delta.x, event.delta.y};
            out.pressure = event.pressure;
            out.tilt = {event.tilt.x, event.tilt.y};
            out.twist = event.twist;
            out.contact_size = {event.contact_size.x, event.contact_size.y};
            out.wheel = {event.wheel.x, event.wheel.y};
            out.ray_origin = {event.ray_origin.x, event.ray_origin.y, event.ray_origin.z};
            out.ray_direction = {event.ray_direction.x, event.ray_direction.y, event.ray_direction.z};
            out.velocity = {event.velocity.x, event.velocity.y};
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
            out.pose = to_bridge(event.pose);
            for (const E::SpatialPose &joint : event.joints) out.joints.push_back(to_bridge(joint));
            out.window_size = {event.window_size.x, event.window_size.y};
            out.custom_kind = event.custom_kind;
            out.target_owner = event.target_owner;
            return out;
        }

        bool from_bridge(const InputEventBridge &in, E::InputEvent &out) {
            if (in.kind >= static_cast<std::uint16_t>(E::InputEventType::Count)) return false;
            E::InputEvent event;
            event.type = static_cast<E::InputEventType>(in.kind);
            event.trust = in.trust == 1 ? E::InputTrust::Synthetic : E::InputTrust::Hardware;
            event.cancelled = in.cancelled;
            event.repeat = in.repeat;
            event.derived = in.derived;
            event.primary = in.primary;
            event.has_ray = in.has_ray;
            event.timestamp_ns = in.timestamp_ns;
            event.window = static_cast<SFT::WindowManager::WindowId>(in.window);
            event.device = {static_cast<E::InputDeviceKind>(in.device_kind), in.device_id};
            event.key = static_cast<SFT::WindowManager::KeyboardKey>(in.key);
            event.scancode = in.scancode;
            event.modifiers = in.modifiers;
            event.text = std::string(in.text);
            event.composition_cursor = in.composition_cursor;
            event.composition_selection = in.composition_selection;
            event.pointer_id = in.pointer_id;
            event.pointer_type = static_cast<E::PointerType>(in.pointer_type);
            event.button = static_cast<SFT::WindowManager::MouseButton>(in.button);
            event.buttons = in.buttons;
            event.click_count = in.click_count;
            event.position = {in.position[0], in.position[1]};
            event.delta = {in.delta[0], in.delta[1]};
            event.pressure = in.pressure;
            event.tilt = {in.tilt[0], in.tilt[1]};
            event.twist = in.twist;
            event.contact_size = {in.contact_size[0], in.contact_size[1]};
            event.wheel = {in.wheel[0], in.wheel[1]};
            event.ray_origin = {in.ray_origin[0], in.ray_origin[1], in.ray_origin[2]};
            event.ray_direction = {in.ray_direction[0], in.ray_direction[1], in.ray_direction[2]};
            event.velocity = {in.velocity[0], in.velocity[1]};
            event.scale = in.scale;
            event.scale_delta = in.scale_delta;
            event.rotation = in.rotation;
            event.rotation_delta = in.rotation_delta;
            event.taps = in.taps;
            event.fingers = in.fingers;
            event.control = in.control;
            event.value = in.value;
            event.raw_value = in.raw_value;
            event.hand = in.hand;
            event.pose = from_bridge(in.pose);
            for (const PoseBridge &joint : in.joints) event.joints.push_back(from_bridge(joint));
            event.window_size = {in.window_size[0], in.window_size[1]};
            event.custom_kind = in.custom_kind;
            if (!in.payload.empty()) {
                auto bytes = std::make_shared<std::vector<std::byte>>(in.payload.size());
                std::memcpy(bytes->data(), in.payload.data(), in.payload.size());
                event.payload = std::shared_ptr<const void>(bytes, bytes->data());
            }
            event.target_owner = in.target_owner;
            out = std::move(event);
            return true;
        }

        struct NavEntry {
            std::unique_ptr<E::UiNavigation> navigation;
        };
        SFT::Async::Mutex<std::unordered_map<std::uint64_t, NavEntry>> &navigations() {
            static SFT::Async::Mutex<std::unordered_map<std::uint64_t, NavEntry>> table;
            return table;
        }
        std::atomic<std::uint64_t> next_navigation{1};

    } // namespace

    std::uint64_t input_listener_add(EngineView &engine, rust::Slice<const std::uint16_t> types, const ListenerOptionsBridge &options, rust::Box<ListenerHandle> handle) {
        E::ListenerOptions opts;
        opts.priority = options.priority;
        opts.phase = options.capture_phase ? E::ListenPhase::Capture : E::ListenPhase::Bubble;
        opts.once = options.once;
        opts.device_kind = static_cast<E::InputDeviceKind>(options.device_kind);
        opts.device_id = options.device_id;
        if (options.window != 0) opts.window = static_cast<SFT::WindowManager::WindowId>(options.window);
        opts.hardware = !options.ignore_hardware;
        opts.synthetic = !options.ignore_synthetic;
        opts.context = E::ContextId{options.context};
        opts.owner = options.owner;
        opts.ignore_capture = options.ignore_capture;
        // `std::function` must be copyable, hence the shared_ptr around the move-only box.
        auto shared = std::make_shared<rust::Box<ListenerHandle>>(std::move(handle));
        E::InputCallback callback = [shared](const E::InputEvent &event) {
            return input_listener_call(**shared, to_bridge(event)) ? E::Propagation::Consume : E::Propagation::Continue;
        };
        if (types.empty()) {
            return engine.input_events().add_listener_all(std::move(callback), std::move(opts)).value;
        }
        std::vector<E::InputEventType> list;
        for (const std::uint16_t type : types) {
            if (type < static_cast<std::uint16_t>(E::InputEventType::Count)) list.push_back(static_cast<E::InputEventType>(type));
        }
        return engine.input_events().add_listener_types(list, std::move(callback), std::move(opts)).value;
    }

    bool input_listener_remove(EngineView &engine, std::uint64_t id) { return engine.input_events().remove_listener(E::ListenerId{id}); }
    std::uint64_t input_owner_new(EngineView &engine) { return engine.input_events().new_owner(); }
    void input_owner_remove(EngineView &engine, std::uint64_t owner) { engine.input_events().remove_owner(owner); }

    std::uint32_t input_context_create(EngineView &engine, rust::Str name, std::int32_t priority, bool modal, bool active) {
        E::ContextOptions options;
        options.priority = priority;
        options.modal = modal;
        options.active = active;
        return engine.input_events().create_context(std::string(name), options).value;
    }
    void input_context_set_active(EngineView &engine, std::uint32_t context, bool active) { engine.input_events().set_context_active(E::ContextId{context}, active); }
    void input_context_destroy(EngineView &engine, std::uint32_t context) { engine.input_events().destroy_context(E::ContextId{context}); }

    bool input_pointer_capture(EngineView &engine, std::uint32_t pointer_id, std::uint64_t owner) { return engine.input_events().capture_pointer(pointer_id, owner); }
    bool input_pointer_release(EngineView &engine, std::uint32_t pointer_id, std::uint64_t owner) { return engine.input_events().release_pointer(pointer_id, owner); }
    std::uint64_t input_pointer_capture_owner(const EngineView &engine, std::uint32_t pointer_id) {
        return const_cast<EngineView &>(engine).input_events().pointer_capture_owner(pointer_id);
    }

    bool input_publish(EngineView &engine, const InputEventBridge &event) {
        E::InputEvent converted;
        if (!from_bridge(event, converted)) return false;
        engine.input_events().dispatch(std::move(converted));
        return true;
    }
    bool input_inject(EngineView &engine, const InputEventBridge &event) {
        E::InputEvent converted;
        if (!from_bridge(event, converted)) return false;
        engine.input_events().inject(std::move(converted));
        return true;
    }

    namespace {
        E::InputEvents &bus(const EngineView &engine) { return const_cast<EngineView &>(engine).input_events(); }
    } // namespace

    bool input_state_key_down(const EngineView &engine, std::int32_t key) { return bus(engine).key_down(static_cast<SFT::WindowManager::KeyboardKey>(key)); }
    bool input_state_scancode_down(const EngineView &engine, std::int32_t scancode) { return bus(engine).scancode_down(scancode); }
    bool input_state_controller_button_down(const EngineView &engine, std::uint32_t controller, std::uint32_t button) { return bus(engine).controller_button_down(controller, button); }
    bool input_state_controller_button_pressed(const EngineView &engine, std::uint32_t controller, std::uint32_t button) {
        return bus(engine).controller_button_pressed_this_frame(controller, button);
    }
    bool input_state_controller_button_released(const EngineView &engine, std::uint32_t controller, std::uint32_t button) {
        return bus(engine).controller_button_released_this_frame(controller, button);
    }
    float input_state_controller_axis(const EngineView &engine, std::uint32_t controller, std::uint32_t axis) { return bus(engine).controller_axis(controller, axis); }

    bool input_state_pointer(const EngineView &engine, std::uint32_t pointer_id, PointerInfoBridge &out) {
        const std::optional<E::PointerInfo> info = bus(engine).pointer(pointer_id);
        if (!info) return false;
        out.id = info->id;
        out.pointer_type = static_cast<std::uint8_t>(info->type);
        out.device_kind = static_cast<std::uint8_t>(info->device.kind);
        out.device_id = info->device.id;
        out.position = {info->position.x, info->position.y};
        out.buttons = info->buttons;
        out.active = info->active;
        out.primary = info->primary;
        out.inside_window = info->inside_window;
        out.pressure = info->pressure;
        out.capture_owner = info->capture_owner;
        return true;
    }

    rust::Vec<std::uint32_t> input_state_pointer_ids(const EngineView &engine) {
        rust::Vec<std::uint32_t> out;
        for (const E::PointerInfo &info : bus(engine).pointers()) out.push_back(info.id);
        return out;
    }

    std::array<std::uint32_t, 2> input_state_last_device(const EngineView &engine) {
        const E::InputDevice device = bus(engine).last_device();
        return {static_cast<std::uint32_t>(device.kind), device.id};
    }
    std::uint64_t input_state_events_dispatched(const EngineView &engine) { return bus(engine).events_dispatched(); }

    std::uint64_t input_nav_create(EngineView &engine, const NavOptionsBridge &options, rust::Box<NavOverrideHandle> override_move) {
        E::UiNavigationConfig config;
        config.enabled = options.enabled;
        config.use_left_stick = options.use_left_stick;
        if (options.stick_threshold > 0.0f) config.stick_threshold = options.stick_threshold;
        if (options.repeat_delay_seconds > 0.0f) config.repeat_delay_seconds = options.repeat_delay_seconds;
        if (options.repeat_interval_seconds > 0.0f) config.repeat_interval_seconds = options.repeat_interval_seconds;
        if (options.drag_speed > 0.0f) config.drag_speed = options.drag_speed;
        config.listener_priority = options.listener_priority;
        config.spatial.wrap = options.wrap;
        if (options.cross_axis_weight > 0.0f) config.spatial.cross_axis_weight = options.cross_axis_weight;
        if (options.has_override) {
            auto shared = std::make_shared<rust::Box<NavOverrideHandle>>(std::move(override_move));
            config.spatial.override_move = [shared](const SFT::UI::NavQuery &query) -> std::optional<SFT::UI::NavChoice> {
                std::vector<NavTargetBridge> targets;
                targets.reserve(query.targets.size());
                for (const SFT::UI::InteractionTarget &target : query.targets) {
                    NavTargetBridge item{};
                    item.key = target.key;
                    item.position = {target.box.position.x, target.box.position.y};
                    item.size = {target.box.size.x, target.box.size.y};
                    targets.push_back(item);
                }
                const NavDecisionBridge decision = input_nav_override_call(
                    **shared, rust::Slice<const NavTargetBridge>(targets.data(), targets.size()), query.current.has_value(), query.current.value_or(0u),
                    {query.from.x, query.from.y}, static_cast<std::uint8_t>(query.direction));
                switch (decision.kind) {
                    case 1: return SFT::UI::NavChoice{decision.key};
                    case 2: return SFT::UI::NavChoice{};
                    default: return std::nullopt;
                }
            };
        }
        auto navigation = std::make_unique<E::UiNavigation>(engine, E::navigation_surface(E::foreign_screen_ui(engine)), std::move(config));
        const std::uint64_t id = next_navigation.fetch_add(1);
        navigations().lock()->emplace(id, NavEntry{std::move(navigation)});
        return id;
    }

    void input_nav_destroy(EngineView &, std::uint64_t navigation) {
        NavEntry removed;
        {
            auto table = navigations().lock();
            const auto found = table->find(navigation);
            if (found == table->end()) return;
            removed = std::move(found->second);
            table->erase(found);
        }
    }

    void input_nav_set_enabled(EngineView &, std::uint64_t navigation, bool enabled) {
        auto table = navigations().lock();
        if (const auto found = table->find(navigation); found != table->end()) found->second.navigation->set_enabled(enabled);
    }
    bool input_nav_move(EngineView &, std::uint64_t navigation, std::uint8_t direction) {
        if (direction > 3) return false;
        auto table = navigations().lock();
        const auto found = table->find(navigation);
        return found != table->end() && found->second.navigation->move(static_cast<SFT::UI::NavDirection>(direction));
    }
    void input_nav_activate(EngineView &, std::uint64_t navigation, bool down) {
        auto table = navigations().lock();
        if (const auto found = table->find(navigation); found != table->end()) found->second.navigation->activate(down);
    }
    std::array<std::uint32_t, 2> input_nav_current(const EngineView &, std::uint64_t navigation) {
        auto table = navigations().lock();
        const auto found = table->find(navigation);
        if (found == table->end()) return {0, 0};
        const std::optional<std::uint32_t> current = found->second.navigation->current();
        return {current ? 1u : 0u, current.value_or(0u)};
    }

} // namespace sturdy_rs::input_events
