// The input event bus shim (`Engine/InputEvents.hpp`, `Engine/UiNavigation.hpp`). See `sturdy-sys/src/input_events.rs`.
#pragma once

#include <array>
#include <cstdint>

#include <rust/cxx.h>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::input_events {

    using EngineView = ::sturdy_rs::EngineView;

    struct PoseBridge;
    struct InputEventBridge;
    struct ListenerOptionsBridge;
    struct PointerInfoBridge;
    struct NavOptionsBridge;
    struct NavTargetBridge;
    struct NavDecisionBridge;
    struct ListenerHandle;
    struct NavOverrideHandle;

    std::uint64_t input_listener_add(EngineView &engine, rust::Slice<const std::uint16_t> types, const ListenerOptionsBridge &options,
                                     rust::Box<ListenerHandle> handle);
    bool input_listener_remove(EngineView &engine, std::uint64_t id);
    std::uint64_t input_owner_new(EngineView &engine);
    void input_owner_remove(EngineView &engine, std::uint64_t owner);
    std::uint32_t input_context_create(EngineView &engine, rust::Str name, std::int32_t priority, bool modal, bool active);
    void input_context_set_active(EngineView &engine, std::uint32_t context, bool active);
    void input_context_destroy(EngineView &engine, std::uint32_t context);
    bool input_pointer_capture(EngineView &engine, std::uint32_t pointer_id, std::uint64_t owner);
    bool input_pointer_release(EngineView &engine, std::uint32_t pointer_id, std::uint64_t owner);
    std::uint64_t input_pointer_capture_owner(const EngineView &engine, std::uint32_t pointer_id);
    bool input_publish(EngineView &engine, const InputEventBridge &event);
    bool input_inject(EngineView &engine, const InputEventBridge &event);

    bool input_state_key_down(const EngineView &engine, std::int32_t key);
    bool input_state_scancode_down(const EngineView &engine, std::int32_t scancode);
    bool input_state_controller_button_down(const EngineView &engine, std::uint32_t controller, std::uint32_t button);
    bool input_state_controller_button_pressed(const EngineView &engine, std::uint32_t controller, std::uint32_t button);
    bool input_state_controller_button_released(const EngineView &engine, std::uint32_t controller, std::uint32_t button);
    float input_state_controller_axis(const EngineView &engine, std::uint32_t controller, std::uint32_t axis);
    bool input_state_pointer(const EngineView &engine, std::uint32_t pointer_id, PointerInfoBridge &out);
    rust::Vec<std::uint32_t> input_state_pointer_ids(const EngineView &engine);
    std::array<std::uint32_t, 2> input_state_last_device(const EngineView &engine);
    std::uint64_t input_state_events_dispatched(const EngineView &engine);

    std::uint64_t input_nav_create(EngineView &engine, const NavOptionsBridge &options, rust::Box<NavOverrideHandle> override_move);
    void input_nav_destroy(EngineView &engine, std::uint64_t navigation);
    void input_nav_set_enabled(EngineView &engine, std::uint64_t navigation, bool enabled);
    bool input_nav_move(EngineView &engine, std::uint64_t navigation, std::uint8_t direction);
    void input_nav_activate(EngineView &engine, std::uint64_t navigation, bool down);
    std::array<std::uint32_t, 2> input_nav_current(const EngineView &engine, std::uint64_t navigation);

} // namespace sturdy_rs::input_events
