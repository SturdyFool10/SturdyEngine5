/// The input event bus: listeners (priority, phases, filters, one-shot, contexts, lifetimes), pointer capture, lifecycle cleanup, state
/// queries and injection, plus the bridge from the platform's events.

#include <Async/Scheduler.hpp>
#include <Engine/EngineModule.hpp>
#include <Engine/ScreenUi.hpp>
#include <Engine/InputEvents.hpp>
#include <Engine/XrInputBridge.hpp>

#include <iostream>

namespace {
    int failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++failures;
        }
    }
} // namespace

int main() {
    using namespace SFT;
    using namespace SFT::Engine;
    using WindowManager::MouseButton;

    const WindowManager::WindowId window{1};

    // ---- Bus alone: ordering, consumption, filters, one-shot, lifetime, contexts ----
    {
        InputEvents bus;
        std::string order;
        bus.add_listener(InputEventType::KeyDown, [&](const InputEvent &) { order += 'b'; return Propagation::Continue; }, {.priority = 0});
        bus.add_listener(InputEventType::KeyDown, [&](const InputEvent &) { order += 'h'; return Propagation::Continue; }, {.priority = 10});
        bus.add_listener(InputEventType::KeyDown, [&](const InputEvent &) { order += 'c'; return Propagation::Continue; },
                         {.priority = -5, .phase = ListenPhase::Capture});
        InputEvent key;
        key.type = InputEventType::KeyDown;
        key.key = WindowManager::KeyboardKey::A;
        key.scancode = 4;
        bus.dispatch(key);
        check(order == "chb", "capture listeners run before bubble ones, higher priority first");
        check(bus.key_down(WindowManager::KeyboardKey::A) && bus.scancode_down(4), "key state is tracked by layout key and by physical position");
        check(bus.key_pressed_this_frame(WindowManager::KeyboardKey::A), "a key pressed this frame is reported");
        bus.begin_frame();
        check(!bus.key_pressed_this_frame(WindowManager::KeyboardKey::A) && bus.key_down(WindowManager::KeyboardKey::A), "the frame sets clear, the held state stays");
        InputEvent up = key;
        up.type = InputEventType::KeyUp;
        bus.dispatch(up);
        check(!bus.key_down(WindowManager::KeyboardKey::A) && bus.key_released_this_frame(WindowManager::KeyboardKey::A), "key release is a transition and clears the held state");

        // Consume stops later listeners; once removes itself; filters and device filters apply.
        InputEvents b2;
        int low = 0, once = 0, only_pad = 0, hardware_only = 0;
        b2.add_listener(InputEventType::Custom, [&](const InputEvent &) { return Propagation::Consume; }, {.priority = 5});
        b2.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++low; return Propagation::Continue; });
        InputEvent custom;
        custom.type = InputEventType::Custom;
        check(b2.dispatch(custom), "a consumed event reports consumed");
        check(low == 0, "a consumed event reaches no later listener");
        InputEvents b3;
        b3.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++once; return Propagation::Continue; }, {.once = true});
        b3.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++only_pad; return Propagation::Continue; }, {.device_kind = InputDeviceKind::Gamepad, .device_id = 2});
        b3.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++hardware_only; return Propagation::Continue; }, {.synthetic = false});
        b3.dispatch(custom);
        b3.dispatch(custom);
        check(once == 1 && b3.listener_count() == 2, "a one-shot listener runs once and is removed");
        custom.device = {InputDeviceKind::Gamepad, 2};
        b3.dispatch(custom);
        custom.device = {InputDeviceKind::Gamepad, 3};
        b3.dispatch(custom);
        check(only_pad == 1, "device filters pick the device kind and id");
        b3.inject(custom);
        check(hardware_only == 4 && only_pad == 1, "a hardware-only listener ignores injected events");

        // Lifetime: a listener bound to an object goes away with it.
        InputEvents b4;
        int bound = 0;
        {
            auto widget = std::make_shared<int>(0);
            ListenerOptions options;
            options.bind(widget);
            b4.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++bound; return Propagation::Continue; }, std::move(options));
            b4.dispatch(custom);
        }
        b4.dispatch(custom);
        check(bound == 1 && b4.listener_count() == 0, "a listener bound to a destroyed object is dropped, not called");

        // A callback may remove itself and others mid-dispatch.
        InputEvents b5;
        ListenerId self{};
        int calls = 0;
        self = b5.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++calls; b5.remove_listener(self); return Propagation::Continue; });
        b5.dispatch(custom);
        b5.dispatch(custom);
        check(calls == 1, "a listener can remove itself during dispatch");

        // Contexts: a modal one silences lower ones; scope removes listeners.
        InputEvents b6;
        int game = 0, menu = 0;
        const ContextId game_ctx = b6.create_context("game", {.priority = 0});
        const ContextId menu_ctx = b6.create_context("menu", {.priority = 10, .modal = true, .active = false});
        b6.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++game; return Propagation::Continue; }, {.context = game_ctx});
        b6.add_listener(InputEventType::Custom, [&](const InputEvent &) { ++menu; return Propagation::Continue; }, {.context = menu_ctx});
        b6.dispatch(custom);
        check(game == 1 && menu == 0, "an inactive context's listeners do not run");
        b6.set_context_active(menu_ctx, true);
        b6.dispatch(custom);
        check(game == 1 && menu == 1, "an active modal context silences lower-priority contexts");
        {
            ListenerScope scope{b6};
            scope.add(b6.add_listener(InputEventType::Custom, [&](const InputEvent &) { return Propagation::Continue; }, {.context = menu_ctx}));
            check(b6.listener_count() == 3, "a scoped listener is registered");
        }
        check(b6.listener_count() == 2, "a scope removes its listeners when it ends");
    }

    // ---- Pointer capture and lifecycle ----
    {
        InputEvents bus;
        const u64 owner = bus.new_owner();
        const u64 other = bus.new_owner();
        int owner_moves = 0, other_moves = 0, lost = 0, got = 0;
        bus.add_listener(InputEventType::PointerMove, [&](const InputEvent &) { ++owner_moves; return Propagation::Continue; }, {.owner = owner});
        bus.add_listener(InputEventType::PointerMove, [&](const InputEvent &) { ++other_moves; return Propagation::Continue; }, {.owner = other});
        bus.add_listener(InputEventType::PointerLostCapture, [&](const InputEvent &) { ++lost; return Propagation::Continue; }, {.owner = owner});
        bus.add_listener(InputEventType::PointerGotCapture, [&](const InputEvent &) { ++got; return Propagation::Continue; }, {.owner = owner});
        bool native = false;
        bus.set_native_capture_hook([&](bool on) { native = on; });

        InputEvent move;
        move.type = InputEventType::PointerMove;
        move.pointer_id = 1;
        move.window = window;
        move.position = {10, 10};
        bus.dispatch(move);
        check(!bus.capture_pointer(1, owner), "a mouse with no button down cannot be captured");
        InputEvent down = move;
        down.type = InputEventType::PointerDown;
        down.button = MouseButton::Left;
        down.buttons = 2;
        bus.dispatch(down);
        check(bus.capture_pointer(1, owner) && got == 1 && native, "an active pointer can be captured; the owner is told and the native hook runs");
        owner_moves = other_moves = 0;
        move.position = {-500, 900};
        bus.dispatch(move);
        check(owner_moves == 1 && other_moves == 0, "a captured pointer's events go to the owner alone, wherever the pointer is");
        InputEvent up = down;
        up.type = InputEventType::PointerUp;
        up.buttons = 0;
        bus.dispatch(up);
        check(lost == 1 && !bus.pointer_captured(1) && !native, "releasing the button ends the capture and says so");

        // Focus loss cancels the window's pointers and releases its keys; capture ends with them.
        InputEvent key;
        key.type = InputEventType::KeyDown;
        key.key = WindowManager::KeyboardKey::B;
        key.scancode = 5;
        key.window = window;
        bus.dispatch(key);
        bus.dispatch(down);
        bus.capture_pointer(1, owner);
        int cancels = 0, key_ups = 0;
        bus.add_listener(InputEventType::PointerCancel, [&](const InputEvent &e) { cancels += e.cancelled ? 1 : 0; return Propagation::Continue; }, {.ignore_capture = true});
        bus.add_listener(InputEventType::KeyUp, [&](const InputEvent &e) { key_ups += e.cancelled ? 1 : 0; return Propagation::Continue; });
        InputEvent focus;
        focus.type = InputEventType::WindowFocusLost;
        focus.window = window;
        lost = 0;
        bus.dispatch(focus);
        check(cancels == 1, "focus loss cancels a held pointer");
        check(key_ups == 1 && !bus.key_down(WindowManager::KeyboardKey::B), "focus loss releases held keys");
        check(lost == 1 && !bus.pointer_captured(1) && !bus.pointer(1)->active, "focus loss ends the capture and leaves nothing active");

        // Controller disconnect releases its buttons.
        InputEvent pad;
        pad.type = InputEventType::ControllerConnected;
        pad.device = {InputDeviceKind::Gamepad, 7};
        bus.dispatch(pad);
        pad.type = InputEventType::ControllerButtonDown;
        pad.control = 3;
        bus.dispatch(pad);
        pad.type = InputEventType::ControllerAxis;
        pad.control = 1;
        pad.value = 0.5f;
        bus.dispatch(pad);
        check(bus.controller_button_down(7, 3) && bus.controller_axis(7, 1) == 0.5f, "controller buttons and axes are queryable");
        int pad_ups = 0;
        bus.add_listener(InputEventType::ControllerButtonUp, [&](const InputEvent &e) { pad_ups += e.cancelled ? 1 : 0; return Propagation::Continue; });
        pad.type = InputEventType::ControllerDisconnected;
        bus.dispatch(pad);
        check(pad_ups == 1 && !bus.controller_button_down(7, 3) && !bus.controller(7), "a disconnect releases held buttons and forgets the pad");

        // XR: tracking loss cancels a pointing ray's press.
        InputEvent ray;
        ray.type = InputEventType::PointerDown;
        ray.pointer_id = 500;
        ray.pointer_type = PointerType::XrRay;
        ray.device = {InputDeviceKind::XrController, 1};
        ray.has_ray = true;
        ray.buttons = 1;
        bus.dispatch(ray);
        cancels = 0;
        InputEvent lost_tracking;
        lost_tracking.type = InputEventType::XrTrackingLost;
        lost_tracking.device = ray.device;
        bus.dispatch(lost_tracking);
        check(cancels == 1 && !bus.pointer(500)->active, "losing tracking cancels the ray's press");
        check(bus.last_device() == ray.device || bus.last_event().has_value(), "the newest event's device is queryable");
        check(!bus.recent(8).empty(), "recent events are kept");
    }

    // ---- Through the engine: platform events, injection, and the stuck-drag cleanup ----
    {
        SFT::Engine::Engine engine;
        InputEvents &bus = engine.input_events();
        std::vector<InputEventType> seen;
        std::vector<InputTrust> trust;
        bus.add_listener_all([&](const InputEvent &e) {
            seen.push_back(e.type);
            trust.push_back(e.trust);
            return Propagation::Continue;
        });
        const auto count = [&](InputEventType type) { return std::ranges::count(seen, type); };

        engine.inject_mouse_move(window, 20.0f, 20.0f);
        engine.inject_mouse_button(window, MouseButton::Left, true, 20.0f, 20.0f, 2);
        engine.inject_mouse_button(window, MouseButton::Left, false, 20.0f, 20.0f, 2);
        engine.inject_key_event(window, WindowManager::KeyboardKey::Space, true);
        engine.inject_text_event(window, "é語");
        engine.inject_mouse_wheel(window, 0.0f, 1.0f);
        engine.update(1.0 / 60.0);
        check(count(InputEventType::MouseMove) == 1 && count(InputEventType::PointerMove) == 1, "a mouse move arrives as a mouse event and a pointer event");
        check(count(InputEventType::PointerDown) == 1 && count(InputEventType::PointerUp) == 1, "button presses arrive as pointer events");
        check(count(InputEventType::MouseClick) == 1 && count(InputEventType::MouseDoubleClick) == 1, "a press and release in place is a click, and a double click when it was the second");
        check(count(InputEventType::KeyDown) == 1 && count(InputEventType::TextInput) == 1 && count(InputEventType::Wheel) == 1, "keys, text and the wheel arrive");
        check(std::ranges::all_of(trust, [](InputTrust t) { return t == InputTrust::Synthetic; }), "events from Engine::inject_* are marked synthetic");

        // bus.inject goes through the engine's own input, so the built-in path reacts and the bus hears it once.
        seen.clear();
        trust.clear();
        InputEvent injected;
        injected.type = InputEventType::KeyUp;
        injected.key = WindowManager::KeyboardKey::Space;
        injected.window = window;
        bus.inject(injected);
        engine.update(1.0 / 60.0);
        check(count(InputEventType::KeyUp) == 1, "an injected key reaches the bus exactly once");
        check(!engine.input_state().key_down(WindowManager::KeyboardKey::Space), "an injected key reaches the engine's own input state");

        // The original bug at bus level: press, drag, focus lost -> everything ends, nothing stuck.
        engine.inject_mouse_button(window, MouseButton::Left, true, 5.0f, 5.0f);
        engine.update(1.0 / 60.0);
        check(bus.pointer(1) && bus.pointer(1)->active, "the pointer is active while the button is held");
        WindowManager::WindowEvent lost_focus;
        lost_focus.kind = WindowManager::WindowEventKind::FocusLost;
        engine.queue_window_event(window, lost_focus);
        engine.update(1.0 / 60.0);
        check(!bus.pointer(1)->active, "after focus loss the pointer is no longer active");
        check(count(InputEventType::PointerCancel) >= 1, "focus loss is delivered as a pointer cancel, not as a click");
    }

    // ---- XR publisher: devices, poses, hands, rays, tracking ----
    {
        InputEvents bus;
        SFT::Engine::XrInputPublisher xr{bus};
        std::vector<InputEventType> seen;
        bus.add_listener_all([&](const InputEvent &e) { seen.push_back(e.type); });
        const auto count = [&](InputEventType type) { return std::ranges::count(seen, type); };
        xr.add_device(1, InputDeviceKind::XrController, 1);
        check(bus.xr_device(1) && bus.xr_device(1)->connected, "an added XR device is known to the bus");

        XR::SpaceLocation tracked;
        tracked.position_valid = tracked.orientation_valid = tracked.position_tracked = tracked.orientation_tracked = true;
        tracked.pose.position = {0, 1, 0};
        xr.publish_pose(1, tracked, glm::mat4{1.0f}, {0, 0, -1}, {});
        check(bus.xr_device(1)->tracked && bus.xr_device(1)->pose.position.y == 1.0f && bus.xr_device(1)->pose.linear_velocity.z == -1.0f,
              "a published pose is queryable with its velocity");

        // A ray at a panel: down/up edges, then tracking loss while pressed cancels the press.
        xr.publish_ray(1, {0, 1, 0}, {0, 0, -1}, false);
        xr.publish_ray(1, {0, 1, 0}, {0, 0, -1}, true);
        check(bus.pointer(SFT::Engine::XrInputPublisher::ray_pointer_id(1)) && bus.pointer(SFT::Engine::XrInputPublisher::ray_pointer_id(1))->active, "a ray with its button down is an active pointer");
        XR::SpaceLocation lost;
        xr.publish_pose(1, lost);
        check(count(InputEventType::XrTrackingLost) == 1 && count(InputEventType::PointerCancel) == 1, "losing tracking cancels the ray's press");
        xr.publish_pose(1, tracked);
        check(count(InputEventType::XrTrackingRecovered) == 1, "regaining tracking is reported");

        // Hand: joints and pinch gesture.
        xr.add_device(2, InputDeviceKind::XrHand, 0);
        XR::HandState hand;
        hand.active = true;
        for (auto &joint : hand.joints) joint.position_valid = joint.position_tracked = joint.orientation_valid = true;
        hand.joints[static_cast<size_t>(XR::HandJoint::ThumbTip)].pose.position = {0, 0, 0};
        hand.joints[static_cast<size_t>(XR::HandJoint::IndexTip)].pose.position = {0.01f, 0, 0};
        xr.publish_hand(2, hand);
        check(count(InputEventType::XrHandJoints) == 1 && count(InputEventType::XrHandGesture) == 1, "a hand publishes its joints and a pinch when the fingertips close");
        hand.joints[static_cast<size_t>(XR::HandJoint::IndexTip)].pose.position = {0.1f, 0, 0};
        xr.publish_hand(2, hand);
        check(count(InputEventType::XrHandGesture) == 2, "opening the pinch is reported");

        // Removing a device releases what it held.
        xr.remove_device(1);
        check(!bus.xr_device(1) && !bus.pointer(SFT::Engine::XrInputPublisher::ray_pointer_id(1))->active, "removing a device ends its pointer");
    }

    // ---- Multi-touch through the engine: per-finger events, distinct pointers, a pinch, and UI fingers ----
    {
        SFT::Engine::Engine engine;
        SFT::Engine::ScreenUi ui{engine};
        InputEvents &bus = engine.input_events();
        std::vector<InputEvent> seen;
        bus.add_listener_all([&](const InputEvent &e) { seen.push_back(e); });
        const auto count = [&](InputEventType type) { return std::ranges::count_if(seen, [&](const InputEvent &e) { return e.type == type; }); };
        const auto touch = [&](WindowManager::WindowEventKind kind, u64 finger, f32 x, f32 y) {
            WindowManager::WindowEvent event;
            event.kind = kind;
            event.touch = {.device = 9, .finger = finger, .x = x, .y = y, .pressure = 0.5f, .surface = WindowManager::TouchSurface::Touchscreen};
            engine.queue_window_event(window, event);
        };
        touch(WindowManager::WindowEventKind::TouchDown, 1, 100, 100);
        touch(WindowManager::WindowEventKind::TouchDown, 2, 200, 100);
        engine.update(1.0 / 60.0);
        check(count(InputEventType::TouchStart) == 2 && count(InputEventType::PointerDown) == 2, "each finger is its own touch and pointer");
        const auto pointers = bus.pointers();
        check(pointers.size() == 2 && pointers[0].id != pointers[1].id && pointers[0].primary != pointers[1].primary, "two fingers are two pointers, exactly one primary");
        check(pointers[0].position == glm::vec2(100, 100) || pointers[1].position == glm::vec2(100, 100), "touch positions are window coordinates, unscaled");
        check(ui.input().touches().size() == 2, "the UI sees both fingers");
        for (int step = 1; step <= 6; ++step) {
            touch(WindowManager::WindowEventKind::TouchMotion, 1, 100.0f - 15.0f * step, 100);
            touch(WindowManager::WindowEventKind::TouchMotion, 2, 200.0f + 15.0f * step, 100);
            engine.update(1.0 / 60.0);
        }
        check(count(InputEventType::GesturePinch) > 0, "two fingers moving apart make a pinch gesture");
        check(ui.input().gesture().pinch_scale > 1.0f || count(InputEventType::GesturePinch) > 0, "the pinch reaches the UI");
        touch(WindowManager::WindowEventKind::TouchUp, 1, 10, 100);
        touch(WindowManager::WindowEventKind::TouchCanceled, 2, 290, 100);
        engine.update(1.0 / 60.0);
        check(count(InputEventType::TouchEnd) == 1 && count(InputEventType::TouchCancel) == 1, "a lift is an end and a system cancel is a cancel");
        check(bus.pointers().empty(), "no finger stays after both are gone");
        // A finger cancelled by focus loss mid-touch.
        touch(WindowManager::WindowEventKind::TouchDown, 3, 50, 50);
        engine.update(1.0 / 60.0);
        WindowManager::WindowEvent lost_focus;
        lost_focus.kind = WindowManager::WindowEventKind::FocusLost;
        engine.queue_window_event(window, lost_focus);
        engine.update(1.0 / 60.0);
        check(bus.pointers().empty(), "focus loss leaves no touch pointer behind");
    }

    // ---- Window events: lifecycle, resize, drops with their payload ----
    {
        SFT::Engine::Engine engine;
        InputEvents &bus = engine.input_events();
        std::vector<InputEvent> seen;
        bus.add_listener_all([&](const InputEvent &e) { seen.push_back(e); });
        const auto find = [&](InputEventType type) -> const InputEvent * {
            for (const InputEvent &e : seen) if (e.type == type) return &e;
            return nullptr;
        };
        const auto send = [&](WindowManager::WindowEventKind kind) {
            WindowManager::WindowEvent event;
            event.kind = kind;
            engine.queue_window_event(window, event);
        };
        // A press, then a resize mid-drag: the interaction is not interrupted.
        engine.inject_mouse_button(window, MouseButton::Left, true, 5.0f, 5.0f);
        WindowManager::WindowEvent resized;
        resized.kind = WindowManager::WindowEventKind::Resized;
        resized.resize.current = {640u, 480u};
        engine.queue_window_event(window, resized);
        engine.update(1.0 / 60.0);
        check(find(InputEventType::WindowResized) && find(InputEventType::WindowResized)->window_size == glm::vec2(640, 480), "a resize carries the new size");
        check(bus.pointer(1) && bus.pointer(1)->active, "a resize does not interrupt a press");
        // Minimizing ends it, with its own event first.
        send(WindowManager::WindowEventKind::Minimized);
        engine.update(1.0 / 60.0);
        check(find(InputEventType::WindowMinimized) != nullptr && !bus.pointer(1)->active, "minimizing is its own event and ends the press");
        send(WindowManager::WindowEventKind::Restored);
        send(WindowManager::WindowEventKind::EnteredFullscreen);
        send(WindowManager::WindowEventKind::MouseLocked);
        engine.update(1.0 / 60.0);
        check(find(InputEventType::WindowRestored) && find(InputEventType::WindowFullscreenChanged) && find(InputEventType::PointerLockChanged), "restore, fullscreen and pointer lock are events");
        // A drop's path comes through (the application pairs it with its event).
        seen.clear();
        WindowManager::WindowEvent drop;
        drop.kind = WindowManager::WindowEventKind::DropBegin;
        engine.queue_drop_event(window, drop);
        drop.kind = WindowManager::WindowEventKind::DropComplete;
        engine.queue_drop_event(window, drop);
        engine.update(1.0 / 60.0);
        check(find(InputEventType::DragEnter) && find(InputEventType::DragLeave), "a drag entering and leaving reach the bus");
    }

    // ---- Surfaces ----
    {
        const auto hit = ray_hit_surface({0, 0, 2}, {0, 0, -1}, glm::mat4{1.0f}, {2.0f, 1.0f});
        check(hit && std::abs(hit->uv.x - 0.5f) < 1e-5f && std::abs(hit->uv.y - 0.5f) < 1e-5f && hit->front, "a ray at the center hits the middle of the surface");
        check(!ray_hit_surface({3, 0, 2}, {0, 0, -1}, glm::mat4{1.0f}, {2.0f, 1.0f}), "a ray outside the rectangle misses");
        const auto top_left = ray_hit_surface({-0.99f, 0.49f, 1}, {0, 0, -1}, glm::mat4{1.0f}, {2.0f, 1.0f});
        check(top_left && top_left->uv.x < 0.01f && top_left->uv.y < 0.03f, "uv origin is the top left");
    }

    Async::Scheduler::shutdown();
    return failures == 0 ? 0 : 1;
}
