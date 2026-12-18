/// Exercises the input event bus C ABI against a headless `Engine`: listeners (types, consume, remove, release hook), owners and contexts,
/// pointer capture, publish/inject, state queries and controller navigation.

#include <cstdio>
#include <cstring>
#include <vector>

#include <Async/Scheduler.hpp>
#include <Engine/Engine.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "InputEventsFfiTest: %s\n", description);
            ++failures;
        }
    }

    struct Heard {
        std::vector<SturdyInputEventType> types;
        std::vector<SturdyInputTrust> trust;
        std::vector<uint32_t> flags;
        bool consume = false;
        int released = 0;
    };

    SturdyBool STURDY_ABI_CALL on_event(const SturdyInputEvent *event, void *user) {
        auto *heard = static_cast<Heard *>(user);
        heard->types.push_back(event->type);
        heard->trust.push_back(event->trust);
        heard->flags.push_back(event->flags);
        return heard->consume ? STURDY_TRUE : STURDY_FALSE;
    }

    void STURDY_ABI_CALL release_heard(void *user) { ++static_cast<Heard *>(user)->released; }

    SturdyInputEvent pointer_event(SturdyInputEventType type, uint32_t buttons) {
        SturdyInputEvent event{};
        event.struct_size = sizeof(SturdyInputEvent);
        event.type = type;
        event.pointer_id = 7;
        event.pointer_type = STURDY_POINTER_XR_RAY;
        event.device_kind = STURDY_INPUT_DEVICE_XR_CONTROLLER;
        event.device_id = 3;
        event.buttons = buttons;
        event.flags = STURDY_INPUT_FLAG_HAS_RAY | STURDY_INPUT_FLAG_PRIMARY;
        event.ray_direction[2] = -1.0f;
        return event;
    }

} // namespace

int main() {
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;

    SFT::Engine::Engine engine_object;
    const ScopedHandle engine_handle{HandleKind::Engine, &engine_object};
    const SturdyEngine engine{engine_handle.token()};

    // A listener for two kinds hears only those; its release hook runs once it is removed.
    Heard heard;
    const SturdyInputEventType kinds[] = {STURDY_INPUT_EVENT_POINTER_DOWN, STURDY_INPUT_EVENT_POINTER_UP};
    uint64_t listener = 0;
    check(sturdy_input_listener_add(engine, kinds, 2, nullptr, on_event, &heard, release_heard, &listener) == STURDY_OK && listener != 0, "a listener can be added");
    SturdyInputEvent down = pointer_event(STURDY_INPUT_EVENT_POINTER_DOWN, 1);
    SturdyInputEvent move = pointer_event(STURDY_INPUT_EVENT_POINTER_MOVE, 1);
    check(sturdy_input_publish(engine, &move) == STURDY_OK && heard.types.empty(), "a kind the listener did not ask for is not delivered");
    check(sturdy_input_publish(engine, &down) == STURDY_OK && heard.types.size() == 1 && heard.types[0] == STURDY_INPUT_EVENT_POINTER_DOWN, "its kind is delivered");
    check(heard.trust[0] == STURDY_INPUT_TRUST_HARDWARE && (heard.flags[0] & STURDY_INPUT_FLAG_HAS_RAY) != 0, "publish keeps the trust it was given and the ray flag");
    check(sturdy_input_inject_event(engine, &down) == STURDY_OK && heard.trust.back() == STURDY_INPUT_TRUST_SYNTHETIC, "inject marks the event synthetic");

    // The pointer the events described is queryable, and capturable by an owner.
    SturdyInputPointerInfo info{};
    check(sturdy_input_state_pointer(engine, 7, &info) == STURDY_OK && info.active && info.type == STURDY_POINTER_XR_RAY && info.device_id == 3, "the pointer is known and active");
    uint64_t owner = 0;
    check(sturdy_input_owner_new(engine, &owner) == STURDY_OK && owner != 0, "an owner can be made");
    check(sturdy_input_pointer_capture(engine, 7, owner) == STURDY_OK, "an active pointer can be captured");
    uint64_t holder = 0;
    check(sturdy_input_pointer_capture_owner(engine, 7, &holder) == STURDY_OK && holder == owner, "the owner is reported");
    const size_t before = heard.types.size();
    check(sturdy_input_publish(engine, &down) == STURDY_OK && heard.types.size() == before, "a captured pointer's events go to the capturing owner only");
    SturdyInputEvent up = pointer_event(STURDY_INPUT_EVENT_POINTER_UP, 0);
    check(sturdy_input_publish(engine, &up) == STURDY_OK, "the release is published");
    check(sturdy_input_pointer_capture_owner(engine, 7, &holder) == STURDY_OK && holder == 0, "releasing the pointer ends the capture");
    // A pointing ray is always capturable (it has no button to be "down"); a mouse with nothing down is not.
    check(sturdy_input_pointer_capture(engine, 7, owner) == STURDY_OK, "a ray can be captured while it is up");
    check(sturdy_input_pointer_release(engine, 7, owner) == STURDY_OK && sturdy_input_pointer_release(engine, 7, owner) == STURDY_ERROR_NOT_AVAILABLE,
          "a capture is released once");
    SturdyInputEvent mouse_move = pointer_event(STURDY_INPUT_EVENT_POINTER_MOVE, 0);
    mouse_move.pointer_id = 8;
    mouse_move.pointer_type = STURDY_POINTER_MOUSE;
    mouse_move.flags = 0;
    sturdy_input_publish(engine, &mouse_move);
    check(sturdy_input_pointer_capture(engine, 8, owner) == STURDY_ERROR_NOT_AVAILABLE, "a mouse with nothing down cannot be captured");
    check(sturdy_input_state_pointer(engine, 999, &info) == STURDY_ERROR_NOT_AVAILABLE, "an unknown pointer says so");

    // A consuming listener keeps later ones from the event; contexts switch listeners off.
    Heard blocker;
    blocker.consume = true;
    uint64_t blocker_id = 0;
    SturdyInputListenerOptions high{};
    high.struct_size = sizeof(high);
    high.priority = 10;
    check(sturdy_input_listener_add(engine, kinds, 1, &high, on_event, &blocker, nullptr, &blocker_id) == STURDY_OK, "a higher-priority listener can be added");
    const size_t heard_before = heard.types.size();
    check(sturdy_input_publish(engine, &down) == STURDY_OK && blocker.types.size() == 1 && heard.types.size() == heard_before, "a consumed event reaches no later listener");
    check(sturdy_input_listener_remove(engine, blocker_id) == STURDY_OK && sturdy_input_listener_remove(engine, blocker_id) == STURDY_ERROR_NOT_AVAILABLE,
          "a listener is removed once");
    uint32_t context = 0;
    SturdyInputContextOptions context_options{sizeof(context_options), 0, STURDY_FALSE, STURDY_FALSE};
    check(sturdy_input_context_create(engine, "menu", &context_options, &context) == STURDY_OK && context != 0, "a context can be made");
    Heard in_context;
    SturdyInputListenerOptions scoped{};
    scoped.struct_size = sizeof(scoped);
    scoped.context = context;
    uint64_t scoped_id = 0;
    check(sturdy_input_listener_add(engine, kinds, 1, &scoped, on_event, &in_context, nullptr, &scoped_id) == STURDY_OK, "a listener can join a context");
    sturdy_input_publish(engine, &down);
    check(in_context.types.empty(), "a listener in an inactive context is silent");
    check(sturdy_input_context_set_active(engine, context, STURDY_TRUE) == STURDY_OK, "the context can be activated");
    sturdy_input_publish(engine, &down);
    check(in_context.types.size() == 1, "an active context's listener hears events");
    check(sturdy_input_context_destroy(engine, context) == STURDY_OK, "a context can be destroyed");

    check(sturdy_input_listener_remove(engine, listener) == STURDY_OK && heard.released == 1, "removing a listener runs its release hook");

    // Validation.
    SturdyInputEvent bad = down;
    bad.type = STURDY_INPUT_EVENT_FORCE_U32;
    check(sturdy_input_publish(engine, &bad) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown event type is refused");
    check(sturdy_input_publish(engine, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null event is refused");
    check(sturdy_input_listener_add(engine, nullptr, 1, nullptr, on_event, nullptr, nullptr, &listener) == STURDY_ERROR_INVALID_ARGUMENT, "types may not be null");
    check(sturdy_input_listener_add(SturdyEngine{0}, nullptr, 0, nullptr, on_event, nullptr, nullptr, &listener) != STURDY_OK, "a null engine handle is refused");

    // Keyboard state follows published key events, by layout key and by physical position.
    SturdyInputEvent key{};
    key.struct_size = sizeof(key);
    key.type = STURDY_INPUT_EVENT_KEY_DOWN;
    key.key = static_cast<int32_t>(SFT::WindowManager::KeyboardKey::A);
    key.scancode = 4;
    sturdy_input_publish(engine, &key);
    SturdyBool is_down = STURDY_FALSE;
    check(sturdy_input_state_key_down(engine, key.key, &is_down) == STURDY_OK && is_down, "a key is held by its layout key");
    check(sturdy_input_state_scancode_down(engine, 4, &is_down) == STURDY_OK && is_down, "and by its physical position");

    // Controller state and the device behind the newest event.
    SturdyInputEvent pad{};
    pad.struct_size = sizeof(pad);
    pad.type = STURDY_INPUT_EVENT_CONTROLLER_BUTTON_DOWN;
    pad.device_kind = STURDY_INPUT_DEVICE_GAMEPAD;
    pad.device_id = 5;
    pad.control = 2;
    sturdy_input_publish(engine, &pad);
    check(sturdy_input_state_controller_button_down(engine, 5, 2, &is_down) == STURDY_OK && is_down, "a controller button is held");
    SturdyInputDeviceKind last_kind = STURDY_INPUT_DEVICE_UNKNOWN;
    uint32_t last_id = 0;
    check(sturdy_input_state_last_device(engine, &last_kind, &last_id) == STURDY_OK && last_kind == STURDY_INPUT_DEVICE_GAMEPAD && last_id == 5, "the newest event's device is reported");
    pad.type = STURDY_INPUT_EVENT_CONTROLLER_DISCONNECTED;
    sturdy_input_publish(engine, &pad);
    check(sturdy_input_state_controller_button_down(engine, 5, 2, &is_down) == STURDY_OK && !is_down, "a disconnect releases the pad's buttons");

    // Pointer ids.
    uint32_t count = 0;
    uint32_t ids[8] = {};
    check(sturdy_input_state_pointer_ids(engine, nullptr, 0, &count) == STURDY_OK && count >= 1, "pointers can be counted");
    check(sturdy_input_state_pointer_ids(engine, ids, 8, &count) == STURDY_OK && ids[0] == 7, "and listed");

    check(sturdy_input_owner_remove(engine, owner) == STURDY_OK, "an owner can be removed");

    // Navigation: create, disable, destroy; a stale handle is refused.
    SturdyUiNavigation navigation{};
    check(sturdy_ui_navigation_create(engine, nullptr, &navigation) == STURDY_OK && navigation.token != 0, "navigation can be created with defaults");
    SturdyBool has_current = STURDY_TRUE;
    uint32_t key_of = 0;
    check(sturdy_ui_navigation_current(navigation, &has_current, &key_of) == STURDY_OK && !has_current, "the cursor starts on no control");
    check(sturdy_ui_navigation_set_enabled(navigation, STURDY_FALSE) == STURDY_OK, "navigation can be switched off");
    check(sturdy_ui_navigation_destroy(navigation) == STURDY_OK, "navigation can be destroyed");
    check(sturdy_ui_navigation_set_enabled(navigation, STURDY_TRUE) != STURDY_OK, "a destroyed navigation handle is refused");

    // Touch in the screen UI: the scroll settings round-trip, and a UI nobody touched has no fingers.
    SturdyUiScrollSettings scroll{};
    check(sturdy_ui_get_scroll_settings(engine, &scroll) == STURDY_OK && scroll.touch_drag_scroll == STURDY_TRUE && scroll.touch_slop > 0.0f,
          "touch drag scrolling is on by default");
    scroll.touch_slop = 17.0f;
    scroll.touch_drag_scroll = STURDY_FALSE;
    check(sturdy_ui_set_scroll_settings(engine, &scroll) == STURDY_OK, "scroll settings can be set");
    SturdyUiScrollSettings read_back{};
    check(sturdy_ui_get_scroll_settings(engine, &read_back) == STURDY_OK && read_back.touch_slop == 17.0f && read_back.touch_drag_scroll == STURDY_FALSE,
          "scroll settings read back");
    uint32_t touches = 1;
    SturdyBool is_touch = STURDY_TRUE;
    SturdyUiGesture gesture{};
    SturdyUiTouch touch{};
    check(sturdy_ui_touch_count(engine, &touches) == STURDY_OK && touches == 0, "no fingers on an untouched UI");
    check(sturdy_ui_pointer_is_touch(engine, &is_touch) == STURDY_OK && is_touch == STURDY_FALSE, "the pointer is a mouse until a finger drives it");
    check(sturdy_ui_gesture(engine, &gesture) == STURDY_OK && gesture.fingers == 0 && gesture.pinch_scale_delta == 1.0f, "no gesture on an untouched UI");
    check(sturdy_ui_touch_get(engine, 0, &touch) != STURDY_OK, "a touch index out of range is refused");

    SFT::Async::Scheduler::shutdown();
    return failures == 0 ? 0 : 1;
}
