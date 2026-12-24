#include <Engine/InputEvents.hpp>

#include <Ecs/System.hpp>
#include <Engine/EcsEvents.hpp>
#include <Engine/EngineModule.hpp>
#include <Engine/InputState.hpp>
#include <Engine/TouchGestures.hpp>
#include <Engine/WorldUi.hpp>
#include <WindowManager/Gamepad.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ranges>

#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>

namespace SFT::Engine {

    namespace {
        using WindowManager::MouseButton;

        u64 steady_now_ns() noexcept {
            return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }

        u32 button_bit(MouseButton button) noexcept {
            const u32 index = static_cast<u32>(button);
            return index < 32 ? (1U << index) : 0U;
        }

        bool is_mouse_group(InputEventType type) noexcept {
            return type >= InputEventType::MouseMove && type <= InputEventType::ContextMenu;
        }
        bool is_touch_group(InputEventType type) noexcept {
            return type >= InputEventType::TouchStart && type <= InputEventType::TouchCancel;
        }
        bool is_pointer_group(InputEventType type) noexcept {
            return type >= InputEventType::PointerDown && type <= InputEventType::PointerLostCapture;
        }
    } // namespace

    const char *to_string(InputEventType type) noexcept {
        switch (type) {
            case InputEventType::KeyDown: return "KeyDown";
            case InputEventType::KeyUp: return "KeyUp";
            case InputEventType::KeyRepeat: return "KeyRepeat";
            case InputEventType::TextInput: return "TextInput";
            case InputEventType::CompositionStart: return "CompositionStart";
            case InputEventType::CompositionUpdate: return "CompositionUpdate";
            case InputEventType::CompositionEnd: return "CompositionEnd";
            case InputEventType::FocusIn: return "FocusIn";
            case InputEventType::FocusOut: return "FocusOut";
            case InputEventType::MouseMove: return "MouseMove";
            case InputEventType::MouseDown: return "MouseDown";
            case InputEventType::MouseUp: return "MouseUp";
            case InputEventType::MouseClick: return "MouseClick";
            case InputEventType::MouseDoubleClick: return "MouseDoubleClick";
            case InputEventType::MouseEnter: return "MouseEnter";
            case InputEventType::MouseLeave: return "MouseLeave";
            case InputEventType::MouseOver: return "MouseOver";
            case InputEventType::MouseOut: return "MouseOut";
            case InputEventType::Wheel: return "Wheel";
            case InputEventType::ContextMenu: return "ContextMenu";
            case InputEventType::PointerDown: return "PointerDown";
            case InputEventType::PointerUp: return "PointerUp";
            case InputEventType::PointerMove: return "PointerMove";
            case InputEventType::PointerEnter: return "PointerEnter";
            case InputEventType::PointerLeave: return "PointerLeave";
            case InputEventType::PointerOver: return "PointerOver";
            case InputEventType::PointerOut: return "PointerOut";
            case InputEventType::PointerCancel: return "PointerCancel";
            case InputEventType::PointerGotCapture: return "PointerGotCapture";
            case InputEventType::PointerLostCapture: return "PointerLostCapture";
            case InputEventType::TouchStart: return "TouchStart";
            case InputEventType::TouchMove: return "TouchMove";
            case InputEventType::TouchEnd: return "TouchEnd";
            case InputEventType::TouchCancel: return "TouchCancel";
            case InputEventType::GestureTap: return "GestureTap";
            case InputEventType::GestureLongPress: return "GestureLongPress";
            case InputEventType::GesturePanBegin: return "GesturePanBegin";
            case InputEventType::GesturePan: return "GesturePan";
            case InputEventType::GesturePanEnd: return "GesturePanEnd";
            case InputEventType::GestureSwipe: return "GestureSwipe";
            case InputEventType::GesturePinch: return "GesturePinch";
            case InputEventType::GestureRotate: return "GestureRotate";
            case InputEventType::GestureTwoFingerTap: return "GestureTwoFingerTap";
            case InputEventType::ControllerConnected: return "ControllerConnected";
            case InputEventType::ControllerDisconnected: return "ControllerDisconnected";
            case InputEventType::ControllerButtonDown: return "ControllerButtonDown";
            case InputEventType::ControllerButtonUp: return "ControllerButtonUp";
            case InputEventType::ControllerButtonHeld: return "ControllerButtonHeld";
            case InputEventType::ControllerButtonRepeat: return "ControllerButtonRepeat";
            case InputEventType::ControllerAxis: return "ControllerAxis";
            case InputEventType::XrDeviceConnected: return "XrDeviceConnected";
            case InputEventType::XrDeviceDisconnected: return "XrDeviceDisconnected";
            case InputEventType::XrButtonDown: return "XrButtonDown";
            case InputEventType::XrButtonUp: return "XrButtonUp";
            case InputEventType::XrAxis: return "XrAxis";
            case InputEventType::XrPose: return "XrPose";
            case InputEventType::XrHandJoints: return "XrHandJoints";
            case InputEventType::XrHandGesture: return "XrHandGesture";
            case InputEventType::XrTrackingLost: return "XrTrackingLost";
            case InputEventType::XrTrackingRecovered: return "XrTrackingRecovered";
            case InputEventType::DeviceAdded: return "DeviceAdded";
            case InputEventType::DeviceRemoved: return "DeviceRemoved";
            case InputEventType::DeviceRaw: return "DeviceRaw";
            case InputEventType::Custom: return "Custom";
            case InputEventType::DragEnter: return "DragEnter";
            case InputEventType::DragOver: return "DragOver";
            case InputEventType::Drop: return "Drop";
            case InputEventType::DragLeave: return "DragLeave";
            case InputEventType::ClipboardChanged: return "ClipboardChanged";
            case InputEventType::WindowFocusGained: return "WindowFocusGained";
            case InputEventType::WindowFocusLost: return "WindowFocusLost";
            case InputEventType::WindowMinimized: return "WindowMinimized";
            case InputEventType::WindowRestored: return "WindowRestored";
            case InputEventType::WindowMaximized: return "WindowMaximized";
            case InputEventType::WindowShown: return "WindowShown";
            case InputEventType::WindowHidden: return "WindowHidden";
            case InputEventType::WindowResized: return "WindowResized";
            case InputEventType::WindowMoved: return "WindowMoved";
            case InputEventType::WindowCloseRequested: return "WindowCloseRequested";
            case InputEventType::WindowScaleChanged: return "WindowScaleChanged";
            case InputEventType::WindowFullscreenChanged: return "WindowFullscreenChanged";
            case InputEventType::PointerLockChanged: return "PointerLockChanged";
            case InputEventType::Count: break;
        }
        return "Unknown";
    }

    bool is_pointer_event(InputEventType type) noexcept { return is_pointer_group(type); }

    std::optional<SurfaceHit> ray_hit_surface(glm::vec3 origin, glm::vec3 direction, const glm::mat4 &surface_to_world, glm::vec2 size) {
        if (size.x <= 0.0f || size.y <= 0.0f) {
            return std::nullopt;
        }
        const glm::mat4 world_to_surface = glm::inverse(surface_to_world);
        const glm::vec3 o = glm::vec3(world_to_surface * glm::vec4(origin, 1.0f));
        const glm::vec3 d = glm::vec3(world_to_surface * glm::vec4(direction, 0.0f));
        if (std::abs(d.z) < 1e-8f) {
            return std::nullopt;
        }
        const f32 t = -o.z / d.z;
        if (t < 0.0f) {
            return std::nullopt;
        }
        const glm::vec3 local = o + d * t;
        const glm::vec2 uv{local.x / size.x + 0.5f, 0.5f - local.y / size.y};
        if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
            return std::nullopt;
        }
        return SurfaceHit{.uv = uv, .distance = t, .front = o.z > 0.0f};
    }

    // ---- ListenerScope ----

    ListenerScope::~ListenerScope() { reset(); }

    ListenerScope &ListenerScope::operator=(ListenerScope &&other) noexcept {
        if (this != &other) {
            reset();
            bus_ = other.bus_;
            ids_ = std::move(other.ids_);
            other.bus_ = nullptr;
        }
        return *this;
    }

    void ListenerScope::reset() noexcept {
        if (bus_ != nullptr) {
            for (const ListenerId id : ids_) {
                bus_->remove_listener(id);
            }
        }
        ids_.clear();
    }

    // ---- InputEvents ----

    namespace {
        struct Listener {
            ListenerId id;
            std::bitset<input_event_type_count> types;
            InputCallback callback;
            ListenerOptions options;
            std::atomic<bool> dead{false};
        };

        struct HeldKey {
            WindowManager::KeyboardKey key = WindowManager::KeyboardKey::Unknown;
            WindowManager::WindowId window{};
        };

        struct Context {
            std::string name;
            ContextOptions options;
        };
    } // namespace


    struct InputEvents::Impl {
        struct State {
            std::vector<std::shared_ptr<Listener>> listeners;
            std::unordered_map<u32, Context> contexts;
            std::unordered_map<u32, PointerInfo> pointers;
            std::unordered_map<i32, HeldKey> keys_by_scancode;
            std::unordered_set<i32> pressed_frame_keys;
            std::unordered_set<i32> released_frame_keys;
            u32 modifiers = 0;
            std::unordered_map<u32, ControllerState> controllers;
            std::unordered_map<u32, u64> pressed_frame_pad;
            std::unordered_map<u32, u64> released_frame_pad;
            std::unordered_map<u32, XrDeviceState> xr;
            std::deque<InputEvent> history;
            u64 sequence = 0;
            u64 next_listener = 1;
            u64 next_owner = 1;
            u32 next_context = 1;
            InputDevice last_device{};
            std::function<void(bool)> native_hook;
        };

        /// What the platform bridge remembers between events.
        struct Bridge {
            struct Press {
                glm::vec2 position{0.0f};
                u8 clicks = 1;
            };
            struct PadTrack {
                bool mapped = true;
                u32 buttons = 0;
                std::vector<u8> raw_buttons;
                std::unordered_map<u32, f32> axes;
                std::unordered_map<u32, u64> held_since_ns;
                std::unordered_map<u32, u64> last_repeat_ns;
            };
            struct PenTrack {
                glm::vec2 position{0.0f};
                f32 pressure = 0.0f;
                glm::vec2 tilt{0.0f};
                f32 twist = 0.0f;
                u32 buttons = 0;
                bool down = false;
                bool eraser = false;
            };
            u32 mouse_buttons = 0;
            std::unordered_map<u32, Press> presses;
            std::unordered_map<WindowManager::WindowId, bool> composing;
            std::unordered_map<u64, u32> fingers;
            u32 next_finger_pointer = 100;
            std::unordered_map<u32, PenTrack> pens;
            std::unordered_map<u32, PadTrack> pads;
            glm::vec2 last_mouse{0.0f};
            f32 stick_deadzone = 0.08f;
            u32 modifiers = 0;
        };

        Async::Mutex<State> state;
        Engine *engine = nullptr;
        Bridge bridge;
        std::vector<Ecs::SystemHandle> systems;
        std::atomic<u64> sequence_hint{0};
    };

    InputEvents::InputEvents() : impl_(std::make_unique<Impl>()) {}

    // The engine's schedule (which holds the bridge system) is destroyed with the engine, before this member; nothing to unregister.
    InputEvents::~InputEvents() = default;

    // ---- Listeners ----

    ListenerId InputEvents::add_listener(std::initializer_list<InputEventType> types, InputCallback callback, ListenerOptions options) {
        auto listener = std::make_shared<Listener>();
        for (const InputEventType type : types) {
            listener->types.set(static_cast<usize>(type));
        }
        listener->callback = std::move(callback);
        listener->options = std::move(options);
        auto state = impl_->state.lock();
        listener->id = ListenerId{state->next_listener++};
        state->listeners.push_back(listener);
        return listener->id;
    }

    ListenerId InputEvents::add_listener_types(const std::vector<InputEventType> &types, InputCallback callback, ListenerOptions options) {
        auto listener = std::make_shared<Listener>();
        for (const InputEventType type : types) {
            listener->types.set(static_cast<usize>(type));
        }
        listener->callback = std::move(callback);
        listener->options = std::move(options);
        auto state = impl_->state.lock();
        listener->id = ListenerId{state->next_listener++};
        state->listeners.push_back(listener);
        return listener->id;
    }

    ListenerId InputEvents::add_listener_all_impl(InputCallback callback, ListenerOptions options) {
        auto listener = std::make_shared<Listener>();
        listener->types.set();
        listener->callback = std::move(callback);
        listener->options = std::move(options);
        auto state = impl_->state.lock();
        listener->id = ListenerId{state->next_listener++};
        state->listeners.push_back(listener);
        return listener->id;
    }

    bool InputEvents::remove_listener(ListenerId id) {
        auto state = impl_->state.lock();
        const auto found = std::ranges::find_if(state->listeners, [&](const auto &l) { return l->id == id; });
        if (found == state->listeners.end()) {
            return false;
        }
        (*found)->dead.store(true);
        state->listeners.erase(found);
        return true;
    }

    usize InputEvents::listener_count() const { return impl_->state.lock()->listeners.size(); }

    u64 InputEvents::new_owner() noexcept { return impl_->state.lock()->next_owner++; }

    void InputEvents::remove_owner(u64 owner) {
        if (owner == 0) return;
        std::vector<u32> held;
        {
            auto state = impl_->state.lock();
            std::erase_if(state->listeners, [&](const auto &l) {
                if (l->options.owner == owner) {
                    l->dead.store(true);
                    return true;
                }
                return false;
            });
            for (const auto &[id, info] : state->pointers) {
                if (info.capture_owner == owner) held.push_back(id);
            }
        }
        for (const u32 id : held) {
            release_pointer(id, owner);
        }
    }

    // ---- Contexts ----

    ContextId InputEvents::create_context(std::string name, ContextOptions options) {
        auto state = impl_->state.lock();
        const u32 id = state->next_context++;
        state->contexts[id] = Context{std::move(name), options};
        return ContextId{id};
    }

    void InputEvents::set_context_active(ContextId id, bool active) {
        auto state = impl_->state.lock();
        if (const auto found = state->contexts.find(id.value); found != state->contexts.end()) {
            found->second.options.active = active;
        }
    }

    bool InputEvents::context_active(ContextId id) const {
        auto state = impl_->state.lock();
        const auto found = state->contexts.find(id.value);
        return found != state->contexts.end() && found->second.options.active;
    }

    void InputEvents::destroy_context(ContextId id) {
        auto state = impl_->state.lock();
        state->contexts.erase(id.value);
        // Its listeners can never run again; drop them rather than leave them silently inert.
        std::erase_if(state->listeners, [&](const auto &l) {
            if (l->options.context == id) {
                l->dead.store(true);
                return true;
            }
            return false;
        });
    }

    // ---- State updates ----

    namespace {
        using StateRef = InputEvents::Impl::State;

        InputEvent derived_event(InputEventType type, const InputEvent &cause) {
            InputEvent event;
            event.type = type;
            event.trust = cause.trust;
            event.window = cause.window;
            event.device = cause.device;
            event.timestamp_ns = cause.timestamp_ns;
            event.derived = true;
            return event;
        }

        InputEvent pointer_cancel_for(const PointerInfo &info, const InputEvent &cause) {
            InputEvent event = derived_event(InputEventType::PointerCancel, cause);
            event.window = info.window;
            event.device = info.device;
            event.pointer_id = info.id;
            event.pointer_type = info.type;
            event.primary = info.primary;
            event.position = info.position;
            event.cancelled = true;
            return event;
        }

        usize captured_count(const StateRef &state) {
            return static_cast<usize>(std::ranges::count_if(state.pointers, [](const auto &entry) { return entry.second.capture_owner != 0; }));
        }

        void release_capture_locked(StateRef &state, PointerInfo &info, const InputEvent &cause, std::vector<InputEvent> &derived) {
            if (info.capture_owner == 0) return;
            InputEvent lost = derived_event(InputEventType::PointerLostCapture, cause);
            lost.pointer_id = info.id;
            lost.pointer_type = info.type;
            lost.device = info.device;
            lost.window = info.window;
            lost.target_owner = info.capture_owner;
            info.capture_owner = 0;
            derived.push_back(std::move(lost));
            (void)state;
        }

        void apply_state(StateRef &state, const InputEvent &event, std::vector<InputEvent> &derived) {
            switch (event.type) {
                case InputEventType::KeyDown: {
                    state.modifiers = event.modifiers;
                    if (state.keys_by_scancode.emplace(event.scancode, HeldKey{event.key, event.window}).second) {
                        state.pressed_frame_keys.insert(event.scancode);
                    }
                    break;
                }
                case InputEventType::KeyRepeat: state.modifiers = event.modifiers; break;
                case InputEventType::KeyUp: {
                    state.modifiers = event.modifiers;
                    if (state.keys_by_scancode.erase(event.scancode) != 0) {
                        state.released_frame_keys.insert(event.scancode);
                    }
                    break;
                }
                case InputEventType::PointerDown:
                case InputEventType::PointerMove:
                case InputEventType::PointerEnter:
                case InputEventType::PointerOver: {
                    PointerInfo &info = state.pointers[event.pointer_id];
                    info.id = event.pointer_id;
                    info.type = event.pointer_type;
                    info.device = event.device;
                    info.window = event.window;
                    info.position = event.position;
                    info.primary = event.primary;
                    info.pressure = event.pressure;
                    info.buttons = event.buttons;
                    if (event.type == InputEventType::PointerDown) {
                        info.active = true;
                    } else if (event.type == InputEventType::PointerEnter) {
                        info.inside_window = true;
                    }
                    break;
                }
                case InputEventType::PointerLeave: {
                    if (const auto found = state.pointers.find(event.pointer_id); found != state.pointers.end()) {
                        found->second.inside_window = false;
                        // A hovering touch or pen that leaves is gone; a mouse stays known (it may be captured).
                        if (!found->second.active && found->second.capture_owner == 0 && found->second.type != PointerType::Mouse &&
                            found->second.type != PointerType::Virtual && found->second.type != PointerType::XrRay) {
                            state.pointers.erase(found);
                        }
                    }
                    break;
                }
                case InputEventType::PointerUp:
                case InputEventType::PointerCancel: {
                    const auto found = state.pointers.find(event.pointer_id);
                    if (found == state.pointers.end()) break;
                    PointerInfo &info = found->second;
                    info.position = event.position;
                    info.buttons = event.type == InputEventType::PointerCancel ? 0u : event.buttons;
                    const bool still_down = info.type == PointerType::Mouse && info.buttons != 0 && event.type == InputEventType::PointerUp;
                    info.active = still_down;
                    if (!info.active) {
                        release_capture_locked(state, info, event, derived);
                        if (info.type == PointerType::Touch) {
                            state.pointers.erase(found);
                        }
                    }
                    break;
                }
                case InputEventType::ControllerConnected: {
                    ControllerState &pad = state.controllers[event.device.id];
                    pad.id = event.device.id;
                    pad.connected = true;
                    break;
                }
                case InputEventType::ControllerDisconnected: {
                    if (const auto found = state.controllers.find(event.device.id); found != state.controllers.end()) {
                        for (u32 bit = 0; bit < 64; ++bit) {
                            if ((found->second.buttons >> bit) & 1ULL) {
                                InputEvent up = derived_event(InputEventType::ControllerButtonUp, event);
                                up.control = bit;
                                up.cancelled = true;
                                derived.push_back(std::move(up));
                            }
                        }
                        state.controllers.erase(found);
                    }
                    for (auto &[id, info] : state.pointers) {
                        if (info.device == event.device && info.active) {
                            derived.push_back(pointer_cancel_for(info, event));
                        }
                    }
                    break;
                }
                case InputEventType::ControllerButtonDown: {
                    ControllerState &pad = state.controllers[event.device.id];
                    pad.id = event.device.id;
                    pad.connected = true;
                    if (event.control < 64) {
                        const u64 bit = 1ULL << event.control;
                        if ((pad.buttons & bit) == 0) state.pressed_frame_pad[event.device.id] |= bit;
                        pad.buttons |= bit;
                    }
                    break;
                }
                case InputEventType::ControllerButtonUp: {
                    if (const auto found = state.controllers.find(event.device.id); found != state.controllers.end() && event.control < 64) {
                        const u64 bit = 1ULL << event.control;
                        if ((found->second.buttons & bit) != 0) state.released_frame_pad[event.device.id] |= bit;
                        found->second.buttons &= ~bit;
                    }
                    break;
                }
                case InputEventType::ControllerAxis: {
                    ControllerState &pad = state.controllers[event.device.id];
                    pad.id = event.device.id;
                    pad.axes[event.control] = event.value;
                    break;
                }
                case InputEventType::XrDeviceConnected: {
                    XrDeviceState &device = state.xr[event.device.id];
                    device.device = event.device;
                    device.connected = true;
                    break;
                }
                case InputEventType::XrDeviceDisconnected: {
                    if (const auto found = state.xr.find(event.device.id); found != state.xr.end()) {
                        for (const u32 button : found->second.buttons) {
                            InputEvent up = derived_event(InputEventType::XrButtonUp, event);
                            up.control = button;
                            up.cancelled = true;
                            derived.push_back(std::move(up));
                        }
                        state.xr.erase(found);
                    }
                    for (auto &[id, info] : state.pointers) {
                        if (info.device == event.device && info.active) {
                            derived.push_back(pointer_cancel_for(info, event));
                        }
                    }
                    break;
                }
                case InputEventType::XrButtonDown: state.xr[event.device.id].buttons.insert(event.control); break;
                case InputEventType::XrButtonUp:
                    if (const auto found = state.xr.find(event.device.id); found != state.xr.end()) found->second.buttons.erase(event.control);
                    break;
                case InputEventType::XrAxis: state.xr[event.device.id].axes[event.control] = event.value; break;
                case InputEventType::XrPose: {
                    XrDeviceState &device = state.xr[event.device.id];
                    device.device = event.device;
                    device.pose = event.pose;
                    device.tracked = event.pose.tracked;
                    break;
                }
                case InputEventType::XrTrackingLost: {
                    state.xr[event.device.id].tracked = false;
                    // A pointing ray that stops being tracked is not pointing at anything: end what it was doing.
                    for (auto &[id, info] : state.pointers) {
                        if (info.device == event.device && info.active) {
                            derived.push_back(pointer_cancel_for(info, event));
                        }
                    }
                    break;
                }
                case InputEventType::XrTrackingRecovered: state.xr[event.device.id].tracked = true; break;
                case InputEventType::WindowFocusLost:
                case InputEventType::WindowMinimized:
                case InputEventType::WindowHidden:
                case InputEventType::WindowCloseRequested: {
                    // The release of whatever is held goes to another window: end it here, so nothing stays down.
                    for (auto &[id, info] : state.pointers) {
                        if (info.window == event.window && (info.active || info.capture_owner != 0)) {
                            derived.push_back(pointer_cancel_for(info, event));
                        }
                    }
                    std::vector<i32> held;
                    for (const auto &[scancode, key] : state.keys_by_scancode) {
                        if (key.window == event.window) held.push_back(scancode);
                    }
                    for (const i32 scancode : held) {
                        InputEvent up = derived_event(InputEventType::KeyUp, event);
                        up.key = state.keys_by_scancode[scancode].key;
                        up.scancode = scancode;
                        up.cancelled = true;
                        up.device = InputDevice{InputDeviceKind::Keyboard, 0};
                        derived.push_back(std::move(up));
                    }
                    break;
                }
                default: break;
            }
        }
    } // namespace

    // ---- Dispatch ----

    bool InputEvents::dispatch(InputEvent event) {
        thread_local int depth = 0;
        if (depth > 8) {
            Foundation::log_warn("InputEvents: dropping an event cascade deeper than 8 levels ({})", to_string(event.type));
            return false;
        }
        struct DepthGuard {
            DepthGuard() { ++depth; }
            ~DepthGuard() { --depth; }
        } guard;

        std::vector<InputEvent> derived;
        std::vector<std::shared_ptr<Listener>> targets;
        std::function<void(bool)> hook;
        bool hook_value = false;
        {
            auto state = impl_->state.lock();
            if (event.timestamp_ns == 0) event.timestamp_ns = steady_now_ns();
            event.sequence = ++state->sequence;

            // Where a pointer's events go is decided before the event changes the state: a release is still delivered to the capturing owner.
            u64 capture_owner = 0;
            if (event.target_owner != 0) {
                capture_owner = event.target_owner;
            } else if (is_pointer_group(event.type) || is_mouse_group(event.type) || is_touch_group(event.type)) {
                if (const auto found = state->pointers.find(event.pointer_id); found != state->pointers.end()) {
                    capture_owner = found->second.capture_owner;
                }
            }
            const usize captured_before = captured_count(*state);
            apply_state(*state, event, derived);
            const usize captured_after = captured_count(*state) ;
            if (captured_before == 0 && captured_after != 0) { hook = state->native_hook; hook_value = true; }
            if (captured_before != 0 && captured_after == 0) { hook = state->native_hook; hook_value = false; }

            state->last_device = event.device;
            state->history.push_back(event);
            while (state->history.size() > history_capacity) state->history.pop_front();

            // The highest-priority active modal context silences everything below it.
            bool modal_active = false;
            i32 modal_priority = 0;
            for (const auto &[id, context] : state->contexts) {
                if (context.options.active && context.options.modal && (!modal_active || context.options.priority > modal_priority)) {
                    modal_active = true;
                    modal_priority = context.options.priority;
                }
            }
            const bool synthetic = event.trust == InputTrust::Synthetic;
            std::erase_if(state->listeners, [](const auto &l) {
                const bool gone = l->options.has_lifetime && l->options.lifetime.expired();
                if (gone) l->dead.store(true);
                return gone;
            });
            for (const auto &listener : state->listeners) {
                const ListenerOptions &options = listener->options;
                if (!listener->types.test(static_cast<usize>(event.type))) continue;
                if (synthetic ? !options.synthetic : !options.hardware) continue;
                if (options.device_kind != InputDeviceKind::Unknown && options.device_kind != event.device.kind) continue;
                if (options.device_id != 0 && options.device_id != event.device.id) continue;
                if (options.window && *options.window != event.window) continue;
                i32 context_priority = 0;
                if (options.context.value != 0) {
                    const auto context = state->contexts.find(options.context.value);
                    if (context == state->contexts.end() || !context->second.options.active) continue;
                    context_priority = context->second.options.priority;
                }
                if (modal_active && context_priority < modal_priority) continue;
                if (capture_owner != 0 && options.owner != capture_owner && !(options.ignore_capture && event.target_owner == 0)) continue;
                targets.push_back(listener);
            }
            std::ranges::stable_sort(targets, [](const auto &a, const auto &b) {
                if (a->options.phase != b->options.phase) return a->options.phase == ListenPhase::Capture;
                return a->options.priority > b->options.priority;
            });
        }
        if (hook) hook(hook_value);

        bool consumed = false;
        for (const auto &listener : targets) {
            if (listener->dead.load()) continue;
            if (listener->options.filter && !listener->options.filter(event)) continue;
            if (listener->options.once) {
                if (listener->dead.exchange(true)) continue;
                remove_listener(listener->id);
            }
            if (listener->callback(event) == Propagation::Consume) {
                consumed = true;
                break;
            }
        }
        for (InputEvent &follow_up : derived) {
            dispatch(std::move(follow_up));
        }
        return consumed;
    }

    bool InputEvents::inject(InputEvent event) {
        event.trust = InputTrust::Synthetic;
        if (forward_to_engine(event)) {
            return false;
        }
        return dispatch(std::move(event));
    }

    bool InputEvents::forward_to_engine(const InputEvent &event) {
        Engine *engine = impl_->engine;
        if (engine == nullptr) return false;
        const bool mouse_pointer = event.pointer_type == PointerType::Mouse && !event.has_ray;
        switch (event.type) {
            case InputEventType::MouseMove:
            case InputEventType::PointerMove:
                if (event.type == InputEventType::PointerMove && !mouse_pointer) return false;
                engine->inject_mouse_move(event.window, event.position.x, event.position.y, event.delta.x, event.delta.y, event.buttons);
                return true;
            case InputEventType::MouseDown:
            case InputEventType::MouseUp:
            case InputEventType::PointerDown:
            case InputEventType::PointerUp:
                if (is_pointer_group(event.type) && !mouse_pointer) return false;
                engine->inject_mouse_button(event.window, event.button == MouseButton::Unknown ? MouseButton::Left : event.button,
                                            event.type == InputEventType::MouseDown || event.type == InputEventType::PointerDown, event.position.x,
                                            event.position.y, event.click_count == 0 ? u8{1} : event.click_count);
                return true;
            case InputEventType::Wheel: engine->inject_mouse_wheel(event.window, event.wheel.x, event.wheel.y, event.position.x, event.position.y); return true;
            case InputEventType::KeyDown:
            case InputEventType::KeyUp:
            case InputEventType::KeyRepeat:
                engine->inject_key_event(event.window, event.key, event.type != InputEventType::KeyUp, event.modifiers, event.type == InputEventType::KeyRepeat || event.repeat);
                return true;
            case InputEventType::TextInput: engine->inject_text_event(event.window, event.text); return true;
            default: return false;
        }
    }

    // ---- Pointer capture ----

    bool InputEvents::capture_pointer(u32 pointer_id, u64 owner) {
        if (owner == 0) return false;
        std::vector<InputEvent> notices;
        std::function<void(bool)> hook;
        {
            auto state = impl_->state.lock();
            const auto found = state->pointers.find(pointer_id);
            if (found == state->pointers.end()) return false;
            PointerInfo &info = found->second;
            const bool pointing = info.type == PointerType::XrRay || info.type == PointerType::Virtual;
            if (!info.active && !pointing) return false;
            if (info.capture_owner == owner) return true;
            const usize before = captured_count(*state);
            InputEvent cause;
            cause.window = info.window;
            cause.device = info.device;
            cause.timestamp_ns = steady_now_ns();
            release_capture_locked(*state, info, cause, notices);
            info.capture_owner = owner;
            InputEvent got = derived_event(InputEventType::PointerGotCapture, cause);
            got.pointer_id = pointer_id;
            got.pointer_type = info.type;
            got.target_owner = owner;
            notices.push_back(std::move(got));
            if (before == 0) hook = state->native_hook;
        }
        if (hook) hook(true);
        for (InputEvent &notice : notices) dispatch(std::move(notice));
        return true;
    }

    bool InputEvents::release_pointer(u32 pointer_id, u64 owner) {
        std::vector<InputEvent> notices;
        std::function<void(bool)> hook;
        {
            auto state = impl_->state.lock();
            const auto found = state->pointers.find(pointer_id);
            if (found == state->pointers.end() || found->second.capture_owner == 0) return false;
            if (owner != 0 && found->second.capture_owner != owner) return false;
            InputEvent cause;
            cause.window = found->second.window;
            cause.device = found->second.device;
            cause.timestamp_ns = steady_now_ns();
            release_capture_locked(*state, found->second, cause, notices);
            if (captured_count(*state) == 0) hook = state->native_hook;
        }
        if (hook) hook(false);
        for (InputEvent &notice : notices) dispatch(std::move(notice));
        return true;
    }

    u64 InputEvents::pointer_capture_owner(u32 pointer_id) const {
        auto state = impl_->state.lock();
        const auto found = state->pointers.find(pointer_id);
        return found == state->pointers.end() ? 0 : found->second.capture_owner;
    }

    void InputEvents::set_native_capture_hook(std::function<void(bool)> hook) { impl_->state.lock()->native_hook = std::move(hook); }

    // ---- Queries ----

    void InputEvents::begin_frame() {
        auto state = impl_->state.lock();
        state->pressed_frame_keys.clear();
        state->released_frame_keys.clear();
        state->pressed_frame_pad.clear();
        state->released_frame_pad.clear();
    }

    namespace {
        std::optional<i32> held_scancode(const StateRef &state, WindowManager::KeyboardKey key) {
            for (const auto &[scancode, held] : state.keys_by_scancode) {
                if (held.key == key) return scancode;
            }
            return std::nullopt;
        }
    } // namespace

    bool InputEvents::key_down(WindowManager::KeyboardKey key) const { return held_scancode(*impl_->state.lock(), key).has_value(); }

    bool InputEvents::key_pressed_this_frame(WindowManager::KeyboardKey key) const {
        auto state = impl_->state.lock();
        return std::ranges::any_of(state->pressed_frame_keys, [&](i32 scancode) {
            const auto found = state->keys_by_scancode.find(scancode);
            return found != state->keys_by_scancode.end() && found->second.key == key;
        });
    }

    bool InputEvents::key_released_this_frame(WindowManager::KeyboardKey key) const {
        // A released key is no longer in the held table, so the release set is checked by scancode against the history.
        auto state = impl_->state.lock();
        for (auto event = state->history.rbegin(); event != state->history.rend(); ++event) {
            if (event->type == InputEventType::KeyUp && event->key == key && state->released_frame_keys.contains(event->scancode)) return true;
        }
        return false;
    }

    bool InputEvents::scancode_down(i32 scancode) const { return impl_->state.lock()->keys_by_scancode.contains(scancode); }
    u32 InputEvents::modifiers() const { return impl_->state.lock()->modifiers; }

    std::optional<PointerInfo> InputEvents::pointer(u32 pointer_id) const {
        auto state = impl_->state.lock();
        const auto found = state->pointers.find(pointer_id);
        return found == state->pointers.end() ? std::nullopt : std::optional<PointerInfo>{found->second};
    }

    std::vector<PointerInfo> InputEvents::pointers() const {
        auto state = impl_->state.lock();
        std::vector<PointerInfo> out;
        for (const auto &[id, info] : state->pointers) out.push_back(info);
        std::ranges::sort(out, {}, &PointerInfo::id);
        return out;
    }

    std::optional<ControllerState> InputEvents::controller(u32 id) const {
        auto state = impl_->state.lock();
        const auto found = state->controllers.find(id);
        return found == state->controllers.end() ? std::nullopt : std::optional<ControllerState>{found->second};
    }

    bool InputEvents::controller_button_down(u32 id, u32 button) const {
        auto state = impl_->state.lock();
        const auto found = state->controllers.find(id);
        return found != state->controllers.end() && button < 64 && ((found->second.buttons >> button) & 1ULL) != 0;
    }

    bool InputEvents::controller_button_pressed_this_frame(u32 id, u32 button) const {
        auto state = impl_->state.lock();
        const auto found = state->pressed_frame_pad.find(id);
        return found != state->pressed_frame_pad.end() && button < 64 && ((found->second >> button) & 1ULL) != 0;
    }

    bool InputEvents::controller_button_released_this_frame(u32 id, u32 button) const {
        auto state = impl_->state.lock();
        const auto found = state->released_frame_pad.find(id);
        return found != state->released_frame_pad.end() && button < 64 && ((found->second >> button) & 1ULL) != 0;
    }

    f32 InputEvents::controller_axis(u32 id, u32 axis) const {
        auto state = impl_->state.lock();
        const auto found = state->controllers.find(id);
        if (found == state->controllers.end()) return 0.0f;
        const auto value = found->second.axes.find(axis);
        return value == found->second.axes.end() ? 0.0f : value->second;
    }

    std::optional<XrDeviceState> InputEvents::xr_device(u32 id) const {
        auto state = impl_->state.lock();
        const auto found = state->xr.find(id);
        return found == state->xr.end() ? std::nullopt : std::optional<XrDeviceState>{found->second};
    }

    std::optional<InputEvent> InputEvents::last_event() const {
        auto state = impl_->state.lock();
        return state->history.empty() ? std::nullopt : std::optional<InputEvent>{state->history.back()};
    }

    InputDevice InputEvents::last_device() const { return impl_->state.lock()->last_device; }

    std::vector<InputEvent> InputEvents::recent(usize count) const {
        auto state = impl_->state.lock();
        const usize take = std::min(count, state->history.size());
        return std::vector<InputEvent>(state->history.end() - static_cast<std::ptrdiff_t>(take), state->history.end());
    }

    u64 InputEvents::events_dispatched() const { return impl_->state.lock()->sequence; }

    // ---- World UI rays ----

    ListenerId InputEvents::route_rays_to_world_ui(Engine &engine) {
        ListenerOptions options;
        options.priority = -100;
        // The ray's pointer must still be heard when something captured it elsewhere only if the capturing owner is the UI; leave capture alone.
        Engine *engine_ptr = &engine;
        return add_listener({InputEventType::PointerMove, InputEventType::PointerDown, InputEventType::PointerUp, InputEventType::PointerCancel},
                            [engine_ptr](const InputEvent &event) {
                                if (!event.has_ray) return Propagation::Continue;
                                const bool down = event.type != InputEventType::PointerUp && event.type != InputEventType::PointerCancel &&
                                                  (event.buttons & button_bit(MouseButton::Left)) != 0;
                                engine_ptr->world_ui().point(event.ray_origin, event.ray_direction, down);
                                return Propagation::Continue;
                            },
                            std::move(options));
    }

    // ---- Platform bridge ----

    namespace {
        constexpr u32 mouse_pointer_id = 1;
        constexpr u32 pen_pointer_base = 50;
        /// A mouse button released within this many pixels of its press is a click.
        constexpr f32 click_slop_px = 8.0f;
        constexpr u64 pad_repeat_delay_ns = 400'000'000ULL;
        constexpr u64 pad_repeat_interval_ns = 100'000'000ULL;
        /// An axis must move more than this to count as changed.
        constexpr f32 axis_change_epsilon = 0.0005f;

        InputTrust trust_of(const WindowManager::WindowEventSource &source, bool engine_made = false) noexcept {
            return source.synthetic || engine_made ? InputTrust::Synthetic : InputTrust::Hardware;
        }

        InputDevice mouse_device(const WindowManager::WindowEventSource &source) noexcept {
            switch (source.origin) {
                case WindowManager::EventOrigin::Touch: return {InputDeviceKind::Touch, source.device};
                case WindowManager::EventOrigin::Pen: return {InputDeviceKind::Pen, source.device};
                default: return {InputDeviceKind::Mouse, source.device};
            }
        }

        f32 apply_deadzone(f32 value, f32 deadzone) noexcept {
            const f32 magnitude = std::abs(value);
            if (magnitude <= deadzone) return 0.0f;
            return std::copysign((magnitude - deadzone) / (1.0f - deadzone), value);
        }

        /// A mouse event the system made from a finger or pen has a real touch/pen event of its own: only the real mouse is a pointer here.
        bool is_real_mouse(const WindowManager::WindowEventSource &source) noexcept {
            return source.origin == WindowManager::EventOrigin::Hardware;
        }

        InputEventType gesture_event_type(GestureKind kind) noexcept {
            switch (kind) {
                case GestureKind::Tap: return InputEventType::GestureTap;
                case GestureKind::LongPress: return InputEventType::GestureLongPress;
                case GestureKind::PanBegin: return InputEventType::GesturePanBegin;
                case GestureKind::Pan: return InputEventType::GesturePan;
                case GestureKind::PanEnd: return InputEventType::GesturePanEnd;
                case GestureKind::Swipe: return InputEventType::GestureSwipe;
                case GestureKind::Pinch: return InputEventType::GesturePinch;
                case GestureKind::Rotate: return InputEventType::GestureRotate;
                case GestureKind::TwoFingerTap: return InputEventType::GestureTwoFingerTap;
            }
            return InputEventType::GestureTap;
        }

        /// Turns one tick's platform events into bus events. One method per source, so each kind of device can change independently;
        /// the per-device state it keeps between ticks lives in `InputEvents::Impl::Bridge`.
        class PlatformBridge {
          public:
            using Impl = InputEvents::Impl;

            PlatformBridge(InputEvents &bus, Impl::Bridge &bridge, Engine &engine) : bus_(bus), bridge_(bridge), engine_(engine) {}

            // ---- Keyboard and text ----

            void keyboard(const KeyboardEvent &event) {
                InputEvent out;
                out.type = event.pressed() ? (event.repeat ? InputEventType::KeyRepeat : InputEventType::KeyDown) : InputEventType::KeyUp;
                out.trust = trust_of(event.source);
                out.timestamp_ns = event.timestamp_ns;
                out.window = event.window;
                out.device = {InputDeviceKind::Keyboard, event.source.device};
                out.key = event.key_code;
                out.scancode = event.scancode;
                out.modifiers = event.modifiers;
                out.repeat = event.repeat;
                bridge_.modifiers = event.modifiers;
                bus_.dispatch(std::move(out));
            }

            void text_editing(const TextEditingEvent &event) {
                const usize length = strnlen(event.text.utf8, sizeof(event.text.utf8));
                bool &composing = bridge_.composing[event.window];
                InputEvent out;
                out.window = event.window;
                out.timestamp_ns = event.timestamp_ns;
                out.device = {InputDeviceKind::Keyboard, 0};
                out.text.assign(event.text.utf8, length);
                out.composition_cursor = event.text.cursor;
                out.composition_selection = event.text.selection_length;
                if (length != 0 && !composing) {
                    composing = true;
                    InputEvent start = out;
                    start.type = InputEventType::CompositionStart;
                    bus_.dispatch(std::move(start));
                }
                if (length != 0) {
                    out.type = InputEventType::CompositionUpdate;
                    bus_.dispatch(std::move(out));
                } else if (composing) {
                    composing = false;
                    out.type = InputEventType::CompositionEnd;
                    out.cancelled = true;
                    bus_.dispatch(std::move(out));
                }
            }

            void text_input(const TextInputEvent &event) {
                InputEvent out;
                out.window = event.window;
                out.trust = trust_of(event.source);
                out.timestamp_ns = event.timestamp_ns;
                out.device = {InputDeviceKind::Keyboard, event.source.device};
                out.text.assign(event.text.utf8, strnlen(event.text.utf8, sizeof(event.text.utf8)));
                // Committed text ends the composition that produced it.
                if (bool &composing = bridge_.composing[event.window]; composing) {
                    composing = false;
                    InputEvent end = out;
                    end.type = InputEventType::CompositionEnd;
                    bus_.dispatch(std::move(end));
                }
                out.type = InputEventType::TextInput;
                bus_.dispatch(std::move(out));
            }

            // ---- Mouse and pointer ----

            void mouse_move(const MouseMoveEvent &event) {
                const glm::vec2 position{event.mouse.x, event.mouse.y};
                bridge_.last_mouse = position;
                InputEvent move = mouse_base(InputEventType::MouseMove, event.window, event.source, event.timestamp_ns, position);
                move.delta = {event.mouse.delta_x, event.mouse.delta_y};
                InputEvent pointer_move = move;
                pointer_move.type = InputEventType::PointerMove;
                bus_.dispatch(std::move(move));
                if (is_real_mouse(event.source)) bus_.dispatch(std::move(pointer_move));
            }

            void mouse_button(const MouseButtonEvent &event) {
                const u32 bit = button_bit(event.mouse.button_code);
                const glm::vec2 position = event.synthetic ? bridge_.last_mouse : glm::vec2{event.mouse.x, event.mouse.y};
                const bool pressed = event.action == ButtonAction::Pressed;
                if (pressed) bridge_.mouse_buttons |= bit; else bridge_.mouse_buttons &= ~bit;
                InputEvent out = mouse_base(pressed ? InputEventType::MouseDown : InputEventType::MouseUp, event.window, event.source, event.timestamp_ns, position);
                out.trust = trust_of(event.source, false);
                out.button = event.mouse.button_code;
                out.click_count = event.mouse.clicks;
                out.cancelled = event.cancelled;
                // An engine-made release (focus lost) is the hardware's loss, not the application's choice: it keeps Hardware trust.
                InputEvent pointer = out;
                pointer.type = pressed ? InputEventType::PointerDown : (event.cancelled ? InputEventType::PointerCancel : InputEventType::PointerUp);
                pointer.derived = event.synthetic;
                out.derived = event.synthetic;
                const u32 press_key = static_cast<u32>(event.mouse.button_code);
                if (pressed) bridge_.presses[press_key] = {position, event.mouse.clicks};
                bus_.dispatch(out);
                if (is_real_mouse(event.source)) bus_.dispatch(std::move(pointer));
                if (!pressed && !event.cancelled) emit_click_if_released_in_place(out, press_key, position);
                if (!pressed) bridge_.presses.erase(press_key);
            }

            void mouse_wheel(const MouseWheelEvent &event) {
                InputEvent out = mouse_base(InputEventType::Wheel, event.window, event.source, event.timestamp_ns, {event.wheel.mouse_x, event.wheel.mouse_y});
                out.wheel = {event.wheel.x, event.wheel.y};
                bus_.dispatch(std::move(out));
            }

            // ---- Touch ----

            void touch(const TouchEvent &event) {
                using Kind = WindowManager::WindowEventKind;
                const u32 id = finger_pointer(event.touch.finger);
                InputEvent out;
                out.window = event.window;
                out.timestamp_ns = event.timestamp_ns;
                out.device = {InputDeviceKind::Touch, static_cast<u32>(event.touch.device)};
                out.pointer_id = id;
                out.pointer_type = PointerType::Touch;
                out.primary = bridge_.fingers.size() == 1 || id == std::ranges::min(bridge_.fingers | std::views::values);
                // Touch positions arrive in window coordinates already (the window provider scales SDL's normalized ones).
                out.position = {event.touch.x, event.touch.y};
                out.delta = {event.touch.dx, event.touch.dy};
                out.pressure = event.touch.pressure;
                out.button = MouseButton::Left;
                out.buttons = 1;
                InputEvent pointer = out;
                switch (event.kind) {
                    case Kind::TouchDown: {
                        out.type = InputEventType::TouchStart;
                        pointer.type = InputEventType::PointerDown;
                        InputEvent enter = pointer;
                        enter.type = InputEventType::PointerEnter;
                        bus_.dispatch(std::move(enter));
                        break;
                    }
                    case Kind::TouchMotion: out.type = InputEventType::TouchMove; pointer.type = InputEventType::PointerMove; break;
                    case Kind::TouchUp: out.type = InputEventType::TouchEnd; pointer.type = InputEventType::PointerUp; pointer.buttons = 0; break;
                    default:
                        out.type = InputEventType::TouchCancel;
                        pointer.type = InputEventType::PointerCancel;
                        pointer.buttons = 0;
                        out.cancelled = pointer.cancelled = true;
                        break;
                }
                const bool ends = event.kind == Kind::TouchUp || event.kind == Kind::TouchCanceled;
                bus_.dispatch(std::move(out));
                bus_.dispatch(pointer);
                if (ends) {
                    InputEvent leave = pointer;
                    leave.type = InputEventType::PointerLeave;
                    bus_.dispatch(std::move(leave));
                    bridge_.fingers.erase(event.touch.finger);
                }
            }

            // ---- Pen ----

            void pen(const PenEvent &event) {
                using Kind = WindowManager::WindowEventKind;
                const u32 id = pen_pointer_base + event.pen.pen;
                Impl::Bridge::PenTrack &track = bridge_.pens[id];
                update_pen_track(track, event);
                InputEvent out;
                out.window = event.window;
                out.timestamp_ns = event.timestamp_ns;
                out.device = {InputDeviceKind::Pen, event.pen.pen};
                out.pointer_id = id;
                out.pointer_type = PointerType::Pen;
                out.position = track.position;
                out.pressure = track.pressure;
                out.tilt = track.tilt;
                out.twist = track.twist;
                out.button = MouseButton::Left;
                out.buttons = (track.down ? (track.eraser ? 32U : 1U) : 0U) | track.buttons;
                switch (event.kind) {
                    case Kind::PenProximityIn: out.type = InputEventType::PointerEnter; break;
                    case Kind::PenProximityOut:
                        if (track.down) {
                            InputEvent cancel = out;
                            cancel.type = InputEventType::PointerCancel;
                            cancel.cancelled = true;
                            cancel.buttons = 0;
                            bus_.dispatch(std::move(cancel));
                        }
                        track.down = false;
                        out.type = InputEventType::PointerLeave;
                        out.buttons = 0;
                        break;
                    case Kind::PenDown: out.type = InputEventType::PointerDown; break;
                    case Kind::PenUp: track.down = false; out.type = InputEventType::PointerUp; out.buttons = track.buttons; break;
                    default: out.type = InputEventType::PointerMove; break;
                }
                bus_.dispatch(std::move(out));
            }

            // ---- Window state ----

            void window_state(const WindowStateEvent &event) {
                using Kind = WindowManager::WindowEventKind;
                InputEvent out;
                out.window = event.window;
                out.timestamp_ns = event.timestamp_ns;
                out.device = {InputDeviceKind::Mouse, 0};
                out.pointer_id = mouse_pointer_id;
                out.position = bridge_.last_mouse;
                out.buttons = bridge_.mouse_buttons;
                const auto send = [&](InputEventType type) {
                    InputEvent copy = out;
                    copy.type = type;
                    bus_.dispatch(std::move(copy));
                };
                switch (event.kind) {
                    case Kind::MouseEntered:
                        send(InputEventType::MouseEnter); send(InputEventType::MouseOver);
                        send(InputEventType::PointerEnter); send(InputEventType::PointerOver);
                        break;
                    case Kind::MouseLeft:
                        send(InputEventType::PointerOut); send(InputEventType::PointerLeave);
                        send(InputEventType::MouseOut); send(InputEventType::MouseLeave);
                        break;
                    case Kind::FocusGained: send(InputEventType::WindowFocusGained); send(InputEventType::FocusIn); break;
                    case Kind::FocusLost:
                        end_window_holds(event.window);
                        send(InputEventType::FocusOut);
                        send(InputEventType::WindowFocusLost);
                        break;
                    case Kind::Minimized:
                    case Kind::Hidden:
                    case Kind::CloseRequested:
                        // The bus ends what the window held on these (the release would go elsewhere); the mouse's engine-made
                        // releases already arrived through the mouse path.
                        end_window_holds(event.window);
                        send(event.kind == Kind::Minimized ? InputEventType::WindowMinimized
                             : event.kind == Kind::Hidden  ? InputEventType::WindowHidden
                                                           : InputEventType::WindowCloseRequested);
                        break;
                    case Kind::Restored: send(InputEventType::WindowRestored); break;
                    case Kind::Maximized: send(InputEventType::WindowMaximized); break;
                    case Kind::Shown: send(InputEventType::WindowShown); break;
                    case Kind::Resized:
                    case Kind::FramebufferResized:
                        out.window_size = {event.resize.current};
                        send(InputEventType::WindowResized);
                        break;
                    case Kind::Moved: out.position = {event.position}; send(InputEventType::WindowMoved); break;
                    case Kind::ContentScaleChanged:
                    case Kind::DisplayChanged: send(InputEventType::WindowScaleChanged); break;
                    case Kind::EnteredFullscreen: out.value = 1.0f; send(InputEventType::WindowFullscreenChanged); break;
                    case Kind::LeftFullscreen: out.value = 0.0f; send(InputEventType::WindowFullscreenChanged); break;
                    case Kind::MouseLocked: out.value = 1.0f; send(InputEventType::PointerLockChanged); break;
                    case Kind::MouseUnlocked: out.value = 0.0f; send(InputEventType::PointerLockChanged); break;
                    case Kind::ClipboardUpdated: send(InputEventType::ClipboardChanged); break;
                    default: break;
                }
            }

            // ---- Drag and drop (the engine pairs each dropped item with its path or text; see `Engine::queue_drop_event`) ----

            void drops() {
                for (const Engine::DropEvent &drop : engine_.take_bus_drops()) {
                    InputEvent out;
                    out.window = drop.window;
                    out.device = {InputDeviceKind::Mouse, 0};
                    out.position = {drop.position};
                    out.text = drop.data;
                    switch (drop.kind) {
                        case Engine::DropEvent::Kind::Begin: out.type = InputEventType::DragEnter; break;
                        case Engine::DropEvent::Kind::Hover: out.type = InputEventType::DragOver; break;
                        case Engine::DropEvent::Kind::File: out.type = InputEventType::Drop; out.custom_kind = 1; break;
                        case Engine::DropEvent::Kind::Text: out.type = InputEventType::Drop; out.custom_kind = 2; break;
                        case Engine::DropEvent::Kind::Complete: out.type = InputEventType::DragLeave; break;
                    }
                    bus_.dispatch(std::move(out));
                }
            }

            // ---- Gestures (recognized from the fingers by InputState) ----

            void gestures() {
                for (const Gesture &gesture : engine_.input_state().gestures()) {
                    InputEvent out;
                    out.type = gesture_event_type(gesture.kind);
                    out.device = {InputDeviceKind::Touch, 0};
                    out.pointer_type = PointerType::Touch;
                    out.position = {gesture.x, gesture.y};
                    out.delta = {gesture.dx, gesture.dy};
                    out.velocity = {gesture.vx, gesture.vy};
                    out.scale = gesture.scale;
                    out.scale_delta = gesture.scale_delta;
                    out.rotation = gesture.rotation;
                    out.rotation_delta = gesture.rotation_delta;
                    out.taps = gesture.taps;
                    out.fingers = gesture.fingers;
                    bus_.dispatch(std::move(out));
                }
            }

            // ---- Controllers ----

            void controllers() {
                const InputState &input_state = engine_.input_state();
                now_ = steady_now_ns();
                controller_connections(input_state);
                for (const InputState::GamepadFrame &frame : input_state.gamepads()) mapped_gamepad(frame);
                // Joysticks with no gamepad mapping (flight sticks, wheels, pedals): read as the hardware gives them.
                for (auto &[id, track] : bridge_.pads) {
                    if (!track.mapped) raw_joystick(id, track);
                }
            }

          private:
            using PadTrack = Impl::Bridge::PadTrack;

            [[nodiscard]] InputEvent mouse_base(InputEventType type, WindowManager::WindowId window, const WindowManager::WindowEventSource &source,
                                                u64 timestamp, glm::vec2 position) const {
                InputEvent out;
                out.type = type;
                out.trust = trust_of(source);
                out.timestamp_ns = timestamp;
                out.window = window;
                out.device = mouse_device(source);
                out.pointer_id = mouse_pointer_id;
                out.pointer_type = source.origin == WindowManager::EventOrigin::Touch  ? PointerType::Touch
                                   : source.origin == WindowManager::EventOrigin::Pen ? PointerType::Pen
                                                                                       : PointerType::Mouse;
                out.position = position;
                out.buttons = bridge_.mouse_buttons;
                return out;
            }

            /// A release near where its press happened is a click (and a double click, and for the right button a context menu).
            void emit_click_if_released_in_place(const InputEvent &release, u32 press_key, glm::vec2 position) {
                const auto press = bridge_.presses.find(press_key);
                if (press == bridge_.presses.end()) return;
                const glm::vec2 offset = position - press->second.position;
                if (glm::dot(offset, offset) > click_slop_px * click_slop_px) return;
                InputEvent click = release;
                click.type = InputEventType::MouseClick;
                click.click_count = press->second.clicks;
                bus_.dispatch(click);
                if (press->second.clicks == 2) {
                    click.type = InputEventType::MouseDoubleClick;
                    bus_.dispatch(click);
                }
                if (release.button == MouseButton::Right) {
                    click.type = InputEventType::ContextMenu;
                    bus_.dispatch(std::move(click));
                }
            }

            /// The pointer id of a finger, assigning the next one the first time it is seen.
            [[nodiscard]] u32 finger_pointer(u64 finger) {
                if (const auto found = bridge_.fingers.find(finger); found != bridge_.fingers.end()) return found->second;
                const u32 id = bridge_.next_finger_pointer++;
                bridge_.fingers[finger] = id;
                return id;
            }

            static void update_pen_track(Impl::Bridge::PenTrack &track, const PenEvent &event) {
                using Kind = WindowManager::WindowEventKind;
                using WindowManager::PenAxis;
                if (event.kind != Kind::PenAxis && event.kind != Kind::PenButtonDown && event.kind != Kind::PenButtonUp) {
                    track.position = {event.pen.x, event.pen.y};
                }
                if (event.kind == Kind::PenAxis) {
                    switch (event.pen.axis) {
                        case PenAxis::Pressure: track.pressure = event.pen.value; break;
                        case PenAxis::XTilt: track.tilt.x = event.pen.value; break;
                        case PenAxis::YTilt: track.tilt.y = event.pen.value; break;
                        case PenAxis::Rotation: track.twist = event.pen.value; break;
                        default: break;
                    }
                }
                if (event.kind == Kind::PenButtonDown && event.pen.button >= 1 && event.pen.button < 6) track.buttons |= 1U << event.pen.button;
                if (event.kind == Kind::PenButtonUp && event.pen.button >= 1 && event.pen.button < 6) track.buttons &= ~(1U << event.pen.button);
                if (event.kind == Kind::PenDown) {
                    track.down = true;
                    track.eraser = event.pen.eraser;
                }
            }

            /// What a window held ends with it: mouse buttons and any composition in progress.
            void end_window_holds(WindowManager::WindowId window) {
                bridge_.mouse_buttons = 0;
                bridge_.composing[window] = false;
            }

            // ---- controller helpers ----

            void emit_button(u32 id, InputDeviceKind kind, InputEventType type, u32 control, f32 value) {
                InputEvent out;
                out.type = type;
                out.device = {kind, id};
                out.control = control;
                out.value = out.raw_value = value;
                out.timestamp_ns = now_;
                bus_.dispatch(std::move(out));
            }

            void emit_axis(u32 id, InputDeviceKind kind, u32 control, f32 raw, f32 value) {
                InputEvent out;
                out.type = InputEventType::ControllerAxis;
                out.device = {kind, id};
                out.control = control;
                out.raw_value = raw;
                out.value = value;
                out.timestamp_ns = now_;
                bus_.dispatch(std::move(out));
            }

            /// A held button reports Held every tick and Repeat on the repeat schedule; a fresh press only starts the clock.
            void tick_held(PadTrack &track, u32 id, InputDeviceKind kind, u32 control, bool just_pressed) {
                if (just_pressed) {
                    track.held_since_ns[control] = now_;
                    track.last_repeat_ns[control] = now_;
                    return;
                }
                emit_button(id, kind, InputEventType::ControllerButtonHeld, control, 1.0f);
                const u64 since = track.held_since_ns[control];
                u64 &last = track.last_repeat_ns[control];
                if (now_ - since >= pad_repeat_delay_ns && now_ - last >= pad_repeat_interval_ns) {
                    last = now_;
                    emit_button(id, kind, InputEventType::ControllerButtonRepeat, control, 1.0f);
                }
            }

            static void forget_held(PadTrack &track, u32 button) {
                track.held_since_ns.erase(button);
                track.last_repeat_ns.erase(button);
            }

            /// Emits an axis event when `value` differs from what was last reported for the axis.
            void report_axis_change(PadTrack &track, u32 id, InputDeviceKind kind, u32 axis, f32 raw, f32 value) {
                const auto previous = track.axes.find(axis);
                if (previous == track.axes.end() ? value == 0.0f : std::abs(previous->second - value) <= axis_change_epsilon) return;
                track.axes[axis] = value;
                emit_axis(id, kind, axis, raw, value);
            }

            void controller_connections(const InputState &input_state) {
                for (const WindowManager::Gamepads::Event &event : input_state.gamepad_events()) {
                    InputEvent out;
                    out.device = {InputDeviceKind::Gamepad, event.id};
                    if (event.kind == WindowManager::Gamepads::EventKind::Connected) {
                        PadTrack &track = bridge_.pads[event.id];
                        track = {};
                        track.mapped = input_state.gamepad(event.id) != nullptr || WindowManager::Gamepads::state(event.id).has_value();
                        if (!track.mapped) out.device.kind = InputDeviceKind::Joystick;
                        out.type = InputEventType::ControllerConnected;
                    } else {
                        if (const auto found = bridge_.pads.find(event.id); found != bridge_.pads.end()) {
                            if (!found->second.mapped) out.device.kind = InputDeviceKind::Joystick;
                            bridge_.pads.erase(found);
                        }
                        out.type = InputEventType::ControllerDisconnected;
                    }
                    bus_.dispatch(std::move(out));
                }
            }

            void mapped_gamepad(const InputState::GamepadFrame &frame) {
                PadTrack &track = bridge_.pads[frame.id];
                track.mapped = true;
                constexpr InputDeviceKind kind = InputDeviceKind::Gamepad;
                for (u32 button = 0; button < 32; ++button) {
                    const u32 bit = 1U << button;
                    if ((frame.pressed_this_tick & bit) != 0) {
                        emit_button(frame.id, kind, InputEventType::ControllerButtonDown, button, 1.0f);
                        tick_held(track, frame.id, kind, button, true);
                    }
                    if ((frame.released_this_tick & bit) != 0) {
                        emit_button(frame.id, kind, InputEventType::ControllerButtonUp, button, 0.0f);
                        forget_held(track, button);
                    } else if ((frame.state.buttons & bit) != 0 && (frame.pressed_this_tick & bit) == 0) {
                        tick_held(track, frame.id, kind, button, false);
                    }
                }
                track.buttons = frame.state.buttons;
                for (u32 axis = 0; axis < frame.state.axes.size(); ++axis) {
                    const f32 raw = frame.state.axes[axis];
                    const f32 value = axis < 4 ? apply_deadzone(raw, bridge_.stick_deadzone) : raw;
                    report_axis_change(track, frame.id, kind, axis, raw, value);
                }
            }

            void raw_joystick(u32 id, PadTrack &track) {
                const auto raw = WindowManager::Gamepads::raw_state(id);
                if (!raw) return;
                constexpr InputDeviceKind kind = InputDeviceKind::Joystick;
                track.raw_buttons.resize(raw->buttons.size(), 0);
                for (u32 button = 0; button < raw->buttons.size(); ++button) {
                    const bool down = raw->buttons[button] != 0;
                    const bool was = track.raw_buttons[button] != 0;
                    if (down && !was) {
                        emit_button(id, kind, InputEventType::ControllerButtonDown, button, 1.0f);
                        tick_held(track, id, kind, button, true);
                    } else if (!down && was) {
                        emit_button(id, kind, InputEventType::ControllerButtonUp, button, 0.0f);
                        forget_held(track, button);
                    } else if (down) {
                        tick_held(track, id, kind, button, false);
                    }
                    track.raw_buttons[button] = down ? 1 : 0;
                }
                for (u32 axis = 0; axis < raw->axes.size(); ++axis) {
                    report_axis_change(track, id, kind, axis, raw->axes[axis], apply_deadzone(raw->axes[axis], bridge_.stick_deadzone));
                }
            }

            InputEvents &bus_;
            Impl::Bridge &bridge_;
            Engine &engine_;
            /// The tick's timestamp for controller events.
            u64 now_ = 0;
        };
    } // namespace

    void InputEvents::attach(Engine &engine) {
        impl_->engine = &engine;
        Impl *impl = impl_.get();
        InputEvents *bus = this;
        Engine *engine_ptr = &engine;

        // One system, registered after the ones that read the platform and poll the pads, so it sees the whole tick's events in order.
        impl_->systems.push_back(engine.update_schedule().add_system(
            [bus, impl, engine_ptr](Ecs::EventReader<KeyboardEvent> keyboard, Ecs::EventReader<TextInputEvent> text, Ecs::EventReader<TextEditingEvent> editing,
                                    Ecs::EventReader<MouseMoveEvent> mouse_move, Ecs::EventReader<MouseButtonEvent> mouse_button,
                                    Ecs::EventReader<MouseWheelEvent> mouse_wheel, Ecs::EventReader<TouchEvent> touch, Ecs::EventReader<PenEvent> pen,
                                    Ecs::EventReader<WindowStateEvent> window_state) noexcept {
                try {
                    bus->begin_frame();
                    PlatformBridge bridge(*bus, impl->bridge, *engine_ptr);
                    for (const KeyboardEvent &event : keyboard.read()) bridge.keyboard(event);
                    for (const TextEditingEvent &event : editing.read()) bridge.text_editing(event);
                    for (const TextInputEvent &event : text.read()) bridge.text_input(event);
                    for (const MouseMoveEvent &event : mouse_move.read()) bridge.mouse_move(event);
                    for (const MouseButtonEvent &event : mouse_button.read()) bridge.mouse_button(event);
                    for (const MouseWheelEvent &event : mouse_wheel.read()) bridge.mouse_wheel(event);
                    for (const TouchEvent &event : touch.read()) bridge.touch(event);
                    for (const PenEvent &event : pen.read()) bridge.pen(event);
                    for (const WindowStateEvent &event : window_state.read()) bridge.window_state(event);
                    bridge.drops();
                    bridge.gestures();
                    bridge.controllers();
                } catch (const std::exception &error) {
                    Foundation::log_error("InputEvents: bridging platform input failed: {}", error.what());
                }
            }));
    }

} // namespace SFT::Engine
