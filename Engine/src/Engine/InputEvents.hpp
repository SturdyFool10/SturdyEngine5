#pragma once

#include <Foundation/Foundation.hpp>

#include <Async/Mutex.hpp>
#include <WindowManager/Keyboard.hpp>
#include <WindowManager/Window.hpp>
#include <WindowManager/WindowEvent.hpp>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <bitset>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/// One event bus for every kind of input, with listeners, pointer capture, queryable state and injection.
///
/// The platform's events (`KeyboardEvent`, `MouseMoveEvent`, ... in `EcsEvents.hpp`) stay what they are; this layer is built on them and does not
/// replace `InputState` (per-tick polling) or `Actions` (named, rebindable controls). It adds what those do not:
///
///  - **One event type** (`InputEvent`) for keyboard, mouse, pointer (mouse, touch, pen and 3D rays under one set of events), touch, controllers,
///    XR controllers/hands/headsets, drag and drop, focus, and application-defined kinds. Every event says which device made it and whether the
///    hardware or the application did (`InputTrust`).
///  - **Listeners** with ids, priorities, a capture phase before the bubble phase, device/window filters, one-shot, contexts that switch groups
///    on and off (a modal menu silences the game), and lifetimes (a listener bound to an object goes away with it).
///  - **Pointer capture**: a listener owner can take a pointer; until it lets go, every event of that pointer goes to that owner alone, wherever
///    the pointer is. It ends by itself on release, cancel, disconnect or focus loss, and the owner is told (`PointerLostCapture`).
///  - **Lifecycle cleanup**: a focus loss cancels the window's pointers and releases its keys; a controller or XR device that disconnects releases its
///    buttons. State never stays held for an input that can no longer report its end.
///  - **State queries**: held keys by physical key and by layout key, pointers, controller buttons and axes, XR devices, the device behind the
///    latest event, recent history.
///  - **Injection**: `inject` runs an event through the same dispatch as hardware (marked `Synthetic`). Mouse, key and text kinds are also fed
///    to the engine's own UI, so the built-in widgets react to an injected press exactly as to a real one.
///
/// None of this needs the built-in UI; a custom UI listens here (or reads the ECS events) and ignores `UiTree` entirely.
///
/// ```cpp
/// auto &bus = engine.input_events();
/// const auto owner = bus.new_owner();
/// bus.add_listener({InputEventType::PointerDown}, [&](const InputEvent &e) {
///     bus.capture_pointer(e.pointer_id, owner);       // the drag keeps going outside the window
///     return Propagation::Consume;
/// }, {.owner = owner});
/// ```
namespace SFT::Engine {

    class Engine;

    enum class InputDeviceKind : u8 {
        /// "Any" in a filter; on an event, a source that cannot say.
        Unknown,
        Keyboard,
        Mouse,
        Touch,
        Pen,
        Gamepad,
        /// A joystick with no gamepad mapping (flight stick, wheel, pedals).
        Joystick,
        XrController,
        XrHand,
        XrHeadset,
        Midi,
        /// Any other device an application or plug-in feeds in.
        Hid,
        /// Nothing physical: a ray an application aims, a network peer, a script.
        Virtual,
    };

    struct InputDevice {
        InputDeviceKind kind = InputDeviceKind::Unknown;
        u32 id = 0;

        friend bool operator==(const InputDevice &, const InputDevice &) noexcept = default;
    };

    enum class PointerType : u8 { Mouse, Touch, Pen, XrRay, Virtual };

    /// Whether the hardware or the application produced an event.
    enum class InputTrust : u8 { Hardware, Synthetic };

    enum class InputEventType : u16 {
        // -- Keyboard: `key` is the layout's key, `scancode` the physical position. --
        KeyDown,
        KeyUp,
        KeyRepeat,
        /// Text the user entered (`text`), after layout and composition: `beforeinput`/`input` in one.
        TextInput,
        CompositionStart,
        CompositionUpdate,
        CompositionEnd,
        FocusIn,
        FocusOut,

        // -- Mouse (the same motion and buttons also arrive as pointer events). --
        MouseMove,
        MouseDown,
        MouseUp,
        MouseClick,
        MouseDoubleClick,
        MouseEnter,
        MouseLeave,
        MouseOver,
        MouseOut,
        Wheel,
        ContextMenu,

        // -- Pointer: mouse, touch, pen and rays alike. --
        PointerDown,
        PointerUp,
        PointerMove,
        PointerEnter,
        PointerLeave,
        PointerOver,
        PointerOut,
        /// The interaction was aborted (focus lost, device gone); no click follows.
        PointerCancel,
        PointerGotCapture,
        PointerLostCapture,

        // -- Touch, per finger. --
        TouchStart,
        TouchMove,
        TouchEnd,
        TouchCancel,

        // -- Touch gestures, recognized from the fingers (the raw touch events above stay available to build your own). --
        GestureTap,
        GestureLongPress,
        GesturePanBegin,
        GesturePan,
        GesturePanEnd,
        GestureSwipe,
        GesturePinch,
        GestureRotate,
        GestureTwoFingerTap,

        // -- Controllers (mapped gamepads and raw joysticks). --
        ControllerConnected,
        ControllerDisconnected,
        ControllerButtonDown,
        ControllerButtonUp,
        /// Sent every update while a button stays down (`ControllerButtonDown` is the transition, this the continuous state).
        ControllerButtonHeld,
        ControllerButtonRepeat,
        /// A stick, trigger or raw axis changed: `value` is dead-zoned and normalized, `raw_value` as read.
        ControllerAxis,

        // -- XR. --
        XrDeviceConnected,
        XrDeviceDisconnected,
        XrButtonDown,
        XrButtonUp,
        XrAxis,
        /// A device pose (controller, headset, hand wrist) was updated: `pose`.
        XrPose,
        /// A hand's joints were updated: `joints` (26 in OpenXR order) with per-joint validity.
        XrHandJoints,
        XrHandGesture,
        XrTrackingLost,
        XrTrackingRecovered,

        // -- Other devices. --
        DeviceAdded,
        DeviceRemoved,
        /// Raw bytes from a device the engine does not interpret (`payload`).
        DeviceRaw,
        /// An application-defined event (`custom_kind`, `payload`).
        Custom,

        // -- Window. --
        DragEnter,
        DragOver,
        Drop,
        DragLeave,
        ClipboardChanged,
        WindowFocusGained,
        /// The window lost keyboard focus: everything held in it is released and its pointers cancelled.
        WindowFocusLost,
        /// Minimizing, hiding or a close request also end what the window held (the release would go elsewhere), after their own event.
        WindowMinimized,
        WindowRestored,
        WindowMaximized,
        WindowShown,
        WindowHidden,
        /// `window_size` is the new size in window coordinates; an interaction in progress is not interrupted by a resize.
        WindowResized,
        /// `position` is the new top-left on the desktop.
        WindowMoved,
        WindowCloseRequested,
        /// The content scale or the display changed; read `Engine::window_state()` for the new values.
        WindowScaleChanged,
        /// `value` is 1 entering fullscreen, 0 leaving it.
        WindowFullscreenChanged,
        /// The pointer was locked to (1) or released from (0) the window (`value`).
        PointerLockChanged,

        Count,
    };

    inline constexpr usize input_event_type_count = static_cast<usize>(InputEventType::Count);

    [[nodiscard]] const char *to_string(InputEventType type) noexcept;
    [[nodiscard]] bool is_pointer_event(InputEventType type) noexcept;

    struct SpatialPose {
        glm::vec3 position{0.0f};
        glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 linear_velocity{0.0f};
        glm::vec3 angular_velocity{0.0f};
        bool position_valid = false;
        bool orientation_valid = false;
        /// The runtime is actively tracking this (not predicted or lost).
        bool tracked = false;
        /// 0 to 1 where the source reports it, else 1 when tracked.
        f32 confidence = 0.0f;
    };

    struct InputEvent {
        InputEventType type = InputEventType::Custom;
        InputTrust trust = InputTrust::Hardware;
        /// Nanoseconds on the steady clock; 0 is replaced with the time of dispatch.
        u64 timestamp_ns = 0;
        /// Dispatch order, assigned by the bus (0 on an event you have not dispatched).
        u64 sequence = 0;
        WindowManager::WindowId window{};
        InputDevice device{};
        /// The interaction ended abnormally (focus lost, device unplugged): a release with this set is not a click.
        bool cancelled = false;
        /// The bus made this event to clean up after another (a focus loss's key releases).
        bool derived = false;

        // -- Keyboard --
        /// The key the layout produced.
        WindowManager::KeyboardKey key = WindowManager::KeyboardKey::Unknown;
        /// The physical key position (layout-independent).
        i32 scancode = 0;
        u32 modifiers = 0;
        bool repeat = false;
        /// `TextInput` and `Composition*`: UTF-8.
        std::string text;
        i32 composition_cursor = 0;
        i32 composition_selection = 0;

        /// Window events: the size in window coordinates (`WindowResized`).
        glm::vec2 window_size{0.0f};

        // -- Pointer, mouse, touch --
        u32 pointer_id = 0;
        PointerType pointer_type = PointerType::Mouse;
        bool primary = true;
        /// Window coordinates in logical pixels (or the UI's pixels for a ray hit).
        glm::vec2 position{0.0f};
        /// Motion since the last pointer event; for a mouse the hardware's relative motion.
        glm::vec2 delta{0.0f};
        /// The button that changed (down/up), `Left`.. as `MouseButton`.
        WindowManager::MouseButton button = WindowManager::MouseButton::Unknown;
        /// Bit `n` is `MouseButton(n)`, after this event.
        u32 buttons = 0;
        u8 click_count = 0;
        f32 pressure = 0.0f;
        glm::vec2 tilt{0.0f};
        f32 twist = 0.0f;
        glm::vec2 contact_size{0.0f};
        /// `Wheel`: scroll in lines (x right, y up); `pixel_scroll` when the device reports pixels.
        glm::vec2 wheel{0.0f};
        /// A ray the pointer carries (XR, virtual): world-space origin and direction.
        bool has_ray = false;
        glm::vec3 ray_origin{0.0f};
        glm::vec3 ray_direction{0.0f, 0.0f, -1.0f};

        // -- Gestures (`Gesture*`): `position` is the finger or the middle of two, `delta` this tick's pan, `velocity` the speed in pixels/s --
        glm::vec2 velocity{0.0f};
        /// Pinch: size now over size at the start, and the change this tick.
        f32 scale = 1.0f;
        f32 scale_delta = 0.0f;
        /// Rotate: radians since the start (clockwise on screen) and this tick's change.
        f32 rotation = 0.0f;
        f32 rotation_delta = 0.0f;
        /// Tap: consecutive taps (2 = double tap).
        u32 taps = 0;
        u32 fingers = 0;

        // -- Controller / XR --
        /// The button (`Gamepads::Button` for a mapped pad, else the raw index).
        u32 control = 0;
        f32 value = 0.0f;
        f32 raw_value = 0.0f;
        /// Which hand/side for XR (0 left, 1 right, 2 other).
        u8 hand = 2;
        SpatialPose pose;
        std::vector<SpatialPose> joints;

        // -- Application-defined / raw --
        u32 custom_kind = 0;
        std::shared_ptr<const void> payload;

        /// Whom the event is for: when set, only listeners with this owner receive it (capture notices).
        u64 target_owner = 0;
    };

    enum class Propagation : u8 {
        /// Keep going to the remaining listeners.
        Continue,
        /// Stop: no later listener sees this event.
        Consume,
    };

    /// `Capture` listeners run before `Bubble` ones, so an overlay can see (and consume) an event before the application does.
    enum class ListenPhase : u8 { Capture, Bubble };

    struct ListenerId {
        u64 value = 0;
        [[nodiscard]] explicit operator bool() const noexcept { return value != 0; }
        friend bool operator==(const ListenerId &, const ListenerId &) noexcept = default;
    };

    struct ContextId {
        u32 value = 0;
        friend bool operator==(const ContextId &, const ContextId &) noexcept = default;
    };

    struct ContextOptions {
        /// Listeners in a context are only called while it is active. A modal context silences every context with a lower priority (and listeners
        /// with no context, priority 0) while it is active.
        i32 priority = 0;
        bool modal = false;
        bool active = true;
    };

    struct ListenerOptions {
        /// Higher runs first within a phase.
        i32 priority = 0;
        ListenPhase phase = ListenPhase::Bubble;
        /// Removed after its first call.
        bool once = false;
        /// Only events from this kind of device (`Unknown` = any) and, when nonzero, this device.
        InputDeviceKind device_kind = InputDeviceKind::Unknown;
        u32 device_id = 0;
        std::optional<WindowManager::WindowId> window;
        /// Hardware, application-made, or both.
        bool hardware = true;
        bool synthetic = true;
        ContextId context{};
        /// The token this listener acts for: pointer capture routes a captured pointer's events to listeners with the capturing owner only.
        u64 owner = 0;
        /// An observer (a debugger, a state tracker) that wants captured pointers' events too.
        bool ignore_capture = false;
        /// The listener is removed when this object is destroyed (checked at dispatch); set it with `bind`.
        std::weak_ptr<void> lifetime;
        bool has_lifetime = false;
        /// A last test on the event (return false to skip).
        std::function<bool(const InputEvent &)> filter;

        template <class T>
        ListenerOptions &bind(const std::shared_ptr<T> &object) {
            lifetime = object;
            has_lifetime = true;
            return *this;
        }
    };

    using InputCallback = std::function<Propagation(const InputEvent &)>;

    struct PointerInfo {
        u32 id = 0;
        PointerType type = PointerType::Mouse;
        InputDevice device{};
        WindowManager::WindowId window{};
        glm::vec2 position{0.0f};
        u32 buttons = 0;
        /// A button, finger or pen tip is down.
        bool active = false;
        bool primary = true;
        bool inside_window = true;
        f32 pressure = 0.0f;
        /// 0 when not captured.
        u64 capture_owner = 0;
    };

    struct ControllerState {
        u32 id = 0;
        bool connected = false;
        u64 buttons = 0;
        std::unordered_map<u32, f32> axes;
    };

    struct XrDeviceState {
        InputDevice device{};
        bool connected = false;
        bool tracked = false;
        SpatialPose pose;
        std::unordered_set<u32> buttons;
        std::unordered_map<u32, f32> axes;
    };

    class InputEvents;

    /// Removes a listener (or all of a group) when it goes out of scope.
    class ListenerScope {
      public:
        ListenerScope() = default;
        explicit ListenerScope(InputEvents &bus) noexcept : bus_(&bus) {}
        ~ListenerScope();
        ListenerScope(ListenerScope &&other) noexcept : bus_(other.bus_), ids_(std::move(other.ids_)) { other.bus_ = nullptr; }
        ListenerScope &operator=(ListenerScope &&other) noexcept;
        ListenerScope(const ListenerScope &) = delete;
        ListenerScope &operator=(const ListenerScope &) = delete;

        void add(ListenerId id) { ids_.push_back(id); }
        void reset() noexcept;

      private:
        InputEvents *bus_ = nullptr;
        std::vector<ListenerId> ids_;
    };

    class InputEvents {
      public:
        InputEvents();
        ~InputEvents();
        InputEvents(const InputEvents &) = delete;
        InputEvents &operator=(const InputEvents &) = delete;

        // ---- Listeners ----

        /// Registers `callback` for the given event types. A callback may add or remove listeners (itself included) and dispatch further events.
        ListenerId add_listener(std::initializer_list<InputEventType> types, InputCallback callback, ListenerOptions options = {});
        /// `callback` returns a `Propagation`, or nothing (never consumes).
        template <class F>
        ListenerId add_listener(InputEventType type, F &&callback, ListenerOptions options = {}) {
            return add_listener({type}, wrap_callback(std::forward<F>(callback)), std::move(options));
        }
        /// Every event type.
        template <class F>
        ListenerId add_listener_all(F &&callback, ListenerOptions options = {}) {
            return add_listener_all_impl(wrap_callback(std::forward<F>(callback)), std::move(options));
        }
        /// The same for a runtime list of types (what a foreign-language binding has).
        ListenerId add_listener_types(const std::vector<InputEventType> &types, InputCallback callback, ListenerOptions options = {});
        bool remove_listener(ListenerId id);
        [[nodiscard]] usize listener_count() const;

        /// A token for listeners and captures that belong together (a widget, a window, a tool).
        [[nodiscard]] u64 new_owner() noexcept;
        /// Removes every listener of `owner` and releases its pointer captures.
        void remove_owner(u64 owner);

        // ---- Contexts ----

        ContextId create_context(std::string name, ContextOptions options = {});
        void set_context_active(ContextId id, bool active);
        [[nodiscard]] bool context_active(ContextId id) const;
        void destroy_context(ContextId id);

        // ---- Dispatch and injection ----

        /// Runs `event` through the listeners as hardware input (the engine's bridge uses this; the type, trust and device are as given).
        /// Returns true when a listener consumed it.
        bool dispatch(InputEvent event);
        /// Runs an application-made event: marked `Synthetic`, updates state like any other. A mouse, key, text or wheel event is also
        /// fed to the engine's own UI (and comes back through `dispatch` from there, once). Needs `attach`; without an engine it only dispatches.
        bool inject(InputEvent event);

        // ---- Pointer capture ----

        /// `owner` takes `pointer_id`: its events go to that owner alone until `release_pointer`, the pointer's release/cancel, or a focus loss.
        /// Returns false for a pointer that is not active (a mouse with no button down; a touch not on the screen).
        bool capture_pointer(u32 pointer_id, u64 owner);
        /// Releases a capture; `owner` 0 releases whoever holds it. `PointerLostCapture` goes to the previous owner.
        bool release_pointer(u32 pointer_id, u64 owner = 0);
        [[nodiscard]] u64 pointer_capture_owner(u32 pointer_id) const;
        [[nodiscard]] bool pointer_captured(u32 pointer_id) const { return pointer_capture_owner(pointer_id) != 0; }
        /// Platform hook: called with true when the first pointer is captured and false when the last is released, so the window layer can
        /// grab the pointer natively (`WindowControl::set_mouse_capture`). Optional; capture works without it.
        void set_native_capture_hook(std::function<void(bool)> hook);

        // ---- State ----

        /// Clears the "this frame" sets; the engine calls it at the start of every update, before the frame's events are dispatched.
        void begin_frame();
        [[nodiscard]] bool key_down(WindowManager::KeyboardKey key) const;
        [[nodiscard]] bool key_pressed_this_frame(WindowManager::KeyboardKey key) const;
        [[nodiscard]] bool key_released_this_frame(WindowManager::KeyboardKey key) const;
        /// The physical position (`scancode`), the same key whatever the layout.
        [[nodiscard]] bool scancode_down(i32 scancode) const;
        [[nodiscard]] u32 modifiers() const;
        [[nodiscard]] std::optional<PointerInfo> pointer(u32 pointer_id) const;
        [[nodiscard]] std::vector<PointerInfo> pointers() const;
        [[nodiscard]] std::optional<ControllerState> controller(u32 id) const;
        [[nodiscard]] bool controller_button_down(u32 id, u32 button) const;
        [[nodiscard]] bool controller_button_pressed_this_frame(u32 id, u32 button) const;
        [[nodiscard]] bool controller_button_released_this_frame(u32 id, u32 button) const;
        [[nodiscard]] f32 controller_axis(u32 id, u32 axis) const;
        [[nodiscard]] std::optional<XrDeviceState> xr_device(u32 id) const;
        /// Who produced the newest input event (and its type).
        [[nodiscard]] std::optional<InputEvent> last_event() const;
        [[nodiscard]] InputDevice last_device() const;
        /// The newest events, oldest first (at most `history_capacity`).
        [[nodiscard]] std::vector<InputEvent> recent(usize count = 64) const;
        static constexpr usize history_capacity = 256;
        [[nodiscard]] u64 events_dispatched() const;

        // ---- Engine wiring ----

        /// Connects the bus to the engine: forwards `inject` to the engine's own input and installs the system that turns the platform events
        /// into bus events. Called by the engine; a bus can also be used on its own.
        void attach(Engine &engine);
        /// Routes the 3D-ray pointer events (`has_ray`) into the world UI panels: a ray-carrying pointer moves/presses the nearest panel as a mouse would.
        /// Returns the listener (remove it to stop).
        ListenerId route_rays_to_world_ui(Engine &engine);
        /// Sends a mouse/key/text/wheel event to the engine's own input. `inject` calls it; exposed for forwarders.
        bool forward_to_engine(const InputEvent &event);

        ListenerId add_listener_all_impl(InputCallback callback, ListenerOptions options);
        template <class F>
        static InputCallback wrap_callback(F &&callback) {
            if constexpr (std::is_void_v<std::invoke_result_t<F &, const InputEvent &>>) {
                return [fn = std::forward<F>(callback)](const InputEvent &event) mutable {
                    fn(event);
                    return Propagation::Continue;
                };
            } else {
                return InputCallback(std::forward<F>(callback));
            }
        }
        /// Implementation detail (public only so the .cpp's helpers can name it).
        struct Impl;

      private:
        std::unique_ptr<Impl> impl_;
    };

    /// Where a UI's pixel (0..extent) lies on a flat rectangle in space: the primitive for pointing at a world-space UI with something other than the
    /// engine's panel picking (your own raycast, a hand's fingertip, a touch on a virtual screen).
    struct SurfaceHit {
        /// 0..1 across and down the surface (the UI's uv).
        glm::vec2 uv{0.0f};
        /// Distance along the ray in units of the ray direction's length.
        f32 distance = 0.0f;
        /// The ray met the front (+Z) face.
        bool front = true;
    };

    /// Intersects a ray with a rectangle centered on `surface_to_world`'s origin, facing +Z, `size` units across. Empty when it misses or is parallel.
    [[nodiscard]] std::optional<SurfaceHit> ray_hit_surface(glm::vec3 origin, glm::vec3 direction, const glm::mat4 &surface_to_world, glm::vec2 size);

    /// The UI pixel for a hit.
    [[nodiscard]] inline glm::vec2 surface_pixel(const SurfaceHit &hit, glm::vec2 ui_extent) noexcept { return hit.uv * ui_extent; }

} // namespace SFT::Engine
