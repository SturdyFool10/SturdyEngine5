//! One stream of input events for keyboards, mice, pointers (mouse, touch, pen and 3D rays under one set of events), touch and its gestures,
//! controllers, XR devices, drag and drop and window state, with listeners, pointer capture, state queries and injection; plus controller navigation
//! of the screen UI. See `Engine/InputEvents.hpp` for the model; this is the Rust face of it.
//!
//! ```ignore
//! let mut bus = engine.input_events();
//! let owner = bus.new_owner();
//! let _drag = bus.add_listener(&[EventType::PointerDown], ListenerOptions { owner, ..Default::default() }, move |event| {
//!     // capture the pointer so the drag keeps going outside the window
//!     Propagation::Consume
//! });
//! ```

use sturdy_sys::input_events::{ffi, ListenerHandle, NavOverrideHandle};

use crate::engine::Engine;

/// A raw event as the engine sends it: `kind` is an [`EventType`] ordinal (see [`InputEvent::event_type`]).
pub use ffi::InputEventBridge as InputEvent;
pub use ffi::NavTargetBridge as NavTarget;
pub use ffi::PointerInfoBridge as PointerInfo;
pub use ffi::PoseBridge as Pose;

/// What an event is. The numbering is the engine's; new kinds are appended.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[repr(u16)]
pub enum EventType {
    KeyDown = 0,
    KeyUp = 1,
    KeyRepeat = 2,
    TextInput = 3,
    CompositionStart = 4,
    CompositionUpdate = 5,
    CompositionEnd = 6,
    FocusIn = 7,
    FocusOut = 8,
    MouseMove = 9,
    MouseDown = 10,
    MouseUp = 11,
    MouseClick = 12,
    MouseDoubleClick = 13,
    MouseEnter = 14,
    MouseLeave = 15,
    MouseOver = 16,
    MouseOut = 17,
    Wheel = 18,
    ContextMenu = 19,
    PointerDown = 20,
    PointerUp = 21,
    PointerMove = 22,
    PointerEnter = 23,
    PointerLeave = 24,
    PointerOver = 25,
    PointerOut = 26,
    PointerCancel = 27,
    PointerGotCapture = 28,
    PointerLostCapture = 29,
    TouchStart = 30,
    TouchMove = 31,
    TouchEnd = 32,
    TouchCancel = 33,
    GestureTap = 34,
    GestureLongPress = 35,
    GesturePanBegin = 36,
    GesturePan = 37,
    GesturePanEnd = 38,
    GestureSwipe = 39,
    GesturePinch = 40,
    GestureRotate = 41,
    GestureTwoFingerTap = 42,
    ControllerConnected = 43,
    ControllerDisconnected = 44,
    ControllerButtonDown = 45,
    ControllerButtonUp = 46,
    ControllerButtonHeld = 47,
    ControllerButtonRepeat = 48,
    ControllerAxis = 49,
    XrDeviceConnected = 50,
    XrDeviceDisconnected = 51,
    XrButtonDown = 52,
    XrButtonUp = 53,
    XrAxis = 54,
    XrPose = 55,
    XrHandJoints = 56,
    XrHandGesture = 57,
    XrTrackingLost = 58,
    XrTrackingRecovered = 59,
    DeviceAdded = 60,
    DeviceRemoved = 61,
    DeviceRaw = 62,
    Custom = 63,
    DragEnter = 64,
    DragOver = 65,
    Drop = 66,
    DragLeave = 67,
    ClipboardChanged = 68,
    WindowFocusGained = 69,
    WindowFocusLost = 70,
    WindowMinimized = 71,
    WindowRestored = 72,
    WindowMaximized = 73,
    WindowShown = 74,
    WindowHidden = 75,
    WindowResized = 76,
    WindowMoved = 77,
    WindowCloseRequested = 78,
    WindowScaleChanged = 79,
    WindowFullscreenChanged = 80,
    PointerLockChanged = 81,
}

impl EventType {
    /// The kind for an engine ordinal, or `None` for one this build does not know.
    pub fn from_u16(value: u16) -> Option<Self> {
        Some(match value {
            0 => Self::KeyDown,
            1 => Self::KeyUp,
            2 => Self::KeyRepeat,
            3 => Self::TextInput,
            4 => Self::CompositionStart,
            5 => Self::CompositionUpdate,
            6 => Self::CompositionEnd,
            7 => Self::FocusIn,
            8 => Self::FocusOut,
            9 => Self::MouseMove,
            10 => Self::MouseDown,
            11 => Self::MouseUp,
            12 => Self::MouseClick,
            13 => Self::MouseDoubleClick,
            14 => Self::MouseEnter,
            15 => Self::MouseLeave,
            16 => Self::MouseOver,
            17 => Self::MouseOut,
            18 => Self::Wheel,
            19 => Self::ContextMenu,
            20 => Self::PointerDown,
            21 => Self::PointerUp,
            22 => Self::PointerMove,
            23 => Self::PointerEnter,
            24 => Self::PointerLeave,
            25 => Self::PointerOver,
            26 => Self::PointerOut,
            27 => Self::PointerCancel,
            28 => Self::PointerGotCapture,
            29 => Self::PointerLostCapture,
            30 => Self::TouchStart,
            31 => Self::TouchMove,
            32 => Self::TouchEnd,
            33 => Self::TouchCancel,
            34 => Self::GestureTap,
            35 => Self::GestureLongPress,
            36 => Self::GesturePanBegin,
            37 => Self::GesturePan,
            38 => Self::GesturePanEnd,
            39 => Self::GestureSwipe,
            40 => Self::GesturePinch,
            41 => Self::GestureRotate,
            42 => Self::GestureTwoFingerTap,
            43 => Self::ControllerConnected,
            44 => Self::ControllerDisconnected,
            45 => Self::ControllerButtonDown,
            46 => Self::ControllerButtonUp,
            47 => Self::ControllerButtonHeld,
            48 => Self::ControllerButtonRepeat,
            49 => Self::ControllerAxis,
            50 => Self::XrDeviceConnected,
            51 => Self::XrDeviceDisconnected,
            52 => Self::XrButtonDown,
            53 => Self::XrButtonUp,
            54 => Self::XrAxis,
            55 => Self::XrPose,
            56 => Self::XrHandJoints,
            57 => Self::XrHandGesture,
            58 => Self::XrTrackingLost,
            59 => Self::XrTrackingRecovered,
            60 => Self::DeviceAdded,
            61 => Self::DeviceRemoved,
            62 => Self::DeviceRaw,
            63 => Self::Custom,
            64 => Self::DragEnter,
            65 => Self::DragOver,
            66 => Self::Drop,
            67 => Self::DragLeave,
            68 => Self::ClipboardChanged,
            69 => Self::WindowFocusGained,
            70 => Self::WindowFocusLost,
            71 => Self::WindowMinimized,
            72 => Self::WindowRestored,
            73 => Self::WindowMaximized,
            74 => Self::WindowShown,
            75 => Self::WindowHidden,
            76 => Self::WindowResized,
            77 => Self::WindowMoved,
            78 => Self::WindowCloseRequested,
            79 => Self::WindowScaleChanged,
            80 => Self::WindowFullscreenChanged,
            81 => Self::PointerLockChanged,
            _ => return None,
        })
    }
}

/// Conveniences on the raw event.
pub trait InputEventExt {
    /// The event's kind, when this build knows it.
    fn event_type(&self) -> Option<EventType>;
    /// Whether the application (not a device) made it.
    fn is_synthetic(&self) -> bool;
}

impl InputEventExt for InputEvent {
    fn event_type(&self) -> Option<EventType> {
        EventType::from_u16(self.kind)
    }
    fn is_synthetic(&self) -> bool {
        self.trust == 1
    }
}

/// What a listener returns.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Propagation {
    /// Keep going to the remaining listeners.
    Continue,
    /// Stop: no later listener sees the event.
    Consume,
}

/// Which kind of device made an event (`InputEvent::device_kind`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum DeviceKind {
    Unknown = 0,
    Keyboard,
    Mouse,
    Touch,
    Pen,
    Gamepad,
    Joystick,
    XrController,
    XrHand,
    XrHeadset,
    Midi,
    Hid,
    Virtual,
}

/// What a listener hears and when. The default is "everything, in the bubble phase, forever".
#[derive(Debug, Clone, Copy, Default)]
pub struct ListenerOptions {
    /// Higher runs first within a phase.
    pub priority: i32,
    /// Runs before the ordinary (bubble) listeners.
    pub capture_phase: bool,
    /// Removed after its first call.
    pub once: bool,
    /// Only this kind of device ([`DeviceKind::Unknown`] = any) and, when nonzero, this device id.
    pub device_kind: u8,
    pub device_id: u32,
    /// Only this window, when nonzero.
    pub window: u64,
    pub ignore_hardware: bool,
    pub ignore_synthetic: bool,
    /// A context from [`InputEvents::create_context`] (0 = none): the listener runs only while it is active.
    pub context: u32,
    /// An owner from [`InputEvents::new_owner`] (0 = none): captured pointers' events go to the capturing owner's listeners only.
    pub owner: u64,
    /// An observer that wants captured pointers' events too.
    pub ignore_capture: bool,
}

impl From<ListenerOptions> for ffi::ListenerOptionsBridge {
    fn from(options: ListenerOptions) -> Self {
        ffi::ListenerOptionsBridge {
            priority: options.priority,
            capture_phase: options.capture_phase,
            once: options.once,
            device_kind: options.device_kind,
            device_id: options.device_id,
            window: options.window,
            ignore_hardware: options.ignore_hardware,
            ignore_synthetic: options.ignore_synthetic,
            context: options.context,
            owner: options.owner,
            ignore_capture: options.ignore_capture,
        }
    }
}

/// A registered listener.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct ListenerId(pub u64);

/// Where a navigation push goes, as decided by the application.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum NavDecision {
    /// Let the engine pick (the nearest control in that direction).
    Default,
    /// Go to this control (a [`NavTarget::key`]).
    GoTo(u32),
    /// Handled: stay where it is.
    Stay,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum NavDirection {
    Up = 0,
    Down,
    Left,
    Right,
}

/// How controller navigation behaves; the default suits most UIs.
#[derive(Debug, Clone, Copy)]
pub struct NavigationOptions {
    pub enabled: bool,
    /// The left stick also moves between controls (the D-pad always does).
    pub use_left_stick: bool,
    pub stick_threshold: f32,
    pub repeat_delay_seconds: f32,
    pub repeat_interval_seconds: f32,
    /// While the activate button is held the stick drags the cursor freely at this many pixels per second.
    pub drag_speed: f32,
    /// A move past the last control wraps to the far side.
    pub wrap: bool,
    pub cross_axis_weight: f32,
    /// Lower runs later on the bus, so an application listener (higher) can consume a controller event first.
    pub listener_priority: i32,
}

impl Default for NavigationOptions {
    fn default() -> Self {
        Self {
            enabled: true,
            use_left_stick: true,
            stick_threshold: 0.6,
            repeat_delay_seconds: 0.4,
            repeat_interval_seconds: 0.12,
            drag_speed: 600.0,
            wrap: false,
            cross_axis_weight: 2.0,
            listener_priority: -50,
        }
    }
}

/// Controller navigation of the screen UI. Removed when dropped.
pub struct Navigation {
    id: u64,
}

impl Navigation {
    pub fn set_enabled(&self, engine: &mut Engine<'_>, enabled: bool) {
        ffi::input_nav_set_enabled(engine.view_mut(), self.id, enabled);
    }
    /// One step; returns whether the cursor moved.
    pub fn step(&self, engine: &mut Engine<'_>, direction: NavDirection) -> bool {
        ffi::input_nav_move(engine.view_mut(), self.id, direction as u8)
    }
    /// Presses or releases at the cursor (what the activate button does).
    pub fn activate(&self, engine: &mut Engine<'_>, down: bool) {
        ffi::input_nav_activate(engine.view_mut(), self.id, down);
    }
    /// The control the cursor is on (its [`NavTarget::key`]), when it is on one.
    pub fn current(&self, engine: &Engine<'_>) -> Option<u32> {
        let [has, key] = ffi::input_nav_current(engine.view(), self.id);
        (has != 0).then_some(key)
    }
    /// Stops the navigation (also done by dropping it with the engine alive: call this first).
    pub fn destroy(self, engine: &mut Engine<'_>) {
        ffi::input_nav_destroy(engine.view_mut(), self.id);
    }
}

/// The engine's input event bus.
pub struct InputEvents<'e, 'a> {
    engine: &'e mut Engine<'a>,
}

impl<'a> Engine<'a> {
    /// The input event bus: listeners, pointer capture, state queries, injection and controller navigation.
    pub fn input_events(&mut self) -> InputEvents<'_, 'a> {
        InputEvents { engine: self }
    }
}

impl InputEvents<'_, '_> {
    /// Registers `listener` for `types` (empty = every kind). It runs on the thread that dispatches the event (the update thread for platform input);
    /// return [`Propagation::Consume`] to keep later listeners from seeing it.
    pub fn add_listener(
        &mut self,
        types: &[EventType],
        options: ListenerOptions,
        listener: impl Fn(&InputEvent) -> Propagation + Send + Sync + 'static,
    ) -> ListenerId {
        let ordinals: Vec<u16> = types.iter().map(|t| *t as u16).collect();
        let handle = Box::new(ListenerHandle::new(move |event| listener(event) == Propagation::Consume));
        ListenerId(ffi::input_listener_add(self.engine.view_mut(), &ordinals, &options.into(), handle))
    }

    pub fn remove_listener(&mut self, id: ListenerId) -> bool {
        ffi::input_listener_remove(self.engine.view_mut(), id.0)
    }

    /// A token for listeners and captures that belong together (a widget, a tool).
    pub fn new_owner(&mut self) -> u64 {
        ffi::input_owner_new(self.engine.view_mut())
    }

    /// Removes every listener of the owner and releases its pointer captures.
    pub fn remove_owner(&mut self, owner: u64) {
        ffi::input_owner_remove(self.engine.view_mut(), owner);
    }

    /// A group of listeners that can be switched on and off together; a `modal` active context silences every context with a lower priority.
    pub fn create_context(&mut self, name: &str, priority: i32, modal: bool, active: bool) -> u32 {
        ffi::input_context_create(self.engine.view_mut(), name, priority, modal, active)
    }
    pub fn set_context_active(&mut self, context: u32, active: bool) {
        ffi::input_context_set_active(self.engine.view_mut(), context, active);
    }
    /// Removes the context and its listeners.
    pub fn destroy_context(&mut self, context: u32) {
        ffi::input_context_destroy(self.engine.view_mut(), context);
    }

    /// `owner` takes `pointer_id`: its events go to that owner alone until released, the pointer is released or cancelled, or focus is lost. False for a
    /// pointer that is not active (a mouse with no button down).
    pub fn capture_pointer(&mut self, pointer_id: u32, owner: u64) -> bool {
        ffi::input_pointer_capture(self.engine.view_mut(), pointer_id, owner)
    }
    /// `owner` 0 releases whoever holds it.
    pub fn release_pointer(&mut self, pointer_id: u32, owner: u64) -> bool {
        ffi::input_pointer_release(self.engine.view_mut(), pointer_id, owner)
    }
    /// 0 when the pointer is not captured.
    pub fn pointer_capture_owner(&self, pointer_id: u32) -> u64 {
        ffi::input_pointer_capture_owner(self.engine.view(), pointer_id)
    }

    /// Runs an event through the listeners with the trust it carries: how a device backend (MIDI, a custom HID device, an XR runtime) feeds the bus.
    pub fn publish(&mut self, event: &InputEvent) -> bool {
        ffi::input_publish(self.engine.view_mut(), event)
    }
    /// Runs an application-made event: marked synthetic. Mouse, key, text and wheel events also reach the engine's own input (so the built-in UI reacts).
    pub fn inject(&mut self, event: &InputEvent) -> bool {
        ffi::input_inject(self.engine.view_mut(), event)
    }

    /// An event of `kind` with everything else zero, to fill in and [`inject`](Self::inject) or [`publish`](Self::publish).
    pub fn event(kind: EventType) -> InputEvent {
        InputEvent { kind: kind as u16, primary: true, ..Default::default() }
    }

    // -- State ----------------------------------------------------------------------------------------------------------------------

    pub fn key_down(&self, key: i32) -> bool {
        ffi::input_state_key_down(self.engine.view(), key)
    }
    /// By physical position (the same key on any layout).
    pub fn scancode_down(&self, scancode: i32) -> bool {
        ffi::input_state_scancode_down(self.engine.view(), scancode)
    }
    pub fn controller_button_down(&self, controller: u32, button: u32) -> bool {
        ffi::input_state_controller_button_down(self.engine.view(), controller, button)
    }
    /// True on the frame the button went down.
    pub fn controller_button_pressed(&self, controller: u32, button: u32) -> bool {
        ffi::input_state_controller_button_pressed(self.engine.view(), controller, button)
    }
    pub fn controller_button_released(&self, controller: u32, button: u32) -> bool {
        ffi::input_state_controller_button_released(self.engine.view(), controller, button)
    }
    pub fn controller_axis(&self, controller: u32, axis: u32) -> f32 {
        ffi::input_state_controller_axis(self.engine.view(), controller, axis)
    }
    pub fn pointer(&self, pointer_id: u32) -> Option<PointerInfo> {
        let mut info = PointerInfo::default();
        ffi::input_state_pointer(self.engine.view(), pointer_id, &mut info).then_some(info)
    }
    /// The pointers the bus knows (the mouse, each finger on the screen, pens, rays), ascending.
    pub fn pointer_ids(&self) -> Vec<u32> {
        ffi::input_state_pointer_ids(self.engine.view())
    }
    /// The kind (a [`DeviceKind`] ordinal) and id of the device behind the newest event.
    pub fn last_device(&self) -> (u32, u32) {
        let [kind, id] = ffi::input_state_last_device(self.engine.view());
        (kind, id)
    }
    pub fn events_dispatched(&self) -> u64 {
        ffi::input_state_events_dispatched(self.engine.view())
    }

    // -- Controller navigation of the screen UI --------------------------------------------------------------------------------------

    /// Starts controller navigation of the screen UI: the D-pad and the left stick move a cursor between controls by where they are on screen, South
    /// presses the one under it (and with the stick, drags), East sends Escape.
    pub fn navigate(&mut self, options: NavigationOptions) -> Navigation {
        let bridge = ffi::NavOptionsBridge {
            enabled: options.enabled,
            use_left_stick: options.use_left_stick,
            stick_threshold: options.stick_threshold,
            repeat_delay_seconds: options.repeat_delay_seconds,
            repeat_interval_seconds: options.repeat_interval_seconds,
            drag_speed: options.drag_speed,
            wrap: options.wrap,
            cross_axis_weight: options.cross_axis_weight,
            listener_priority: options.listener_priority,
            has_override: false,
        };
        Navigation { id: ffi::input_nav_create(self.engine.view_mut(), &bridge, Box::new(NavOverrideHandle::none())) }
    }

    /// The same, with the application deciding where a push goes: `decide(targets, current, cursor, direction)`.
    pub fn navigate_with(
        &mut self,
        options: NavigationOptions,
        decide: impl Fn(&[NavTarget], Option<u32>, [f32; 2], NavDirection) -> NavDecision + Send + Sync + 'static,
    ) -> Navigation {
        let bridge = ffi::NavOptionsBridge {
            enabled: options.enabled,
            use_left_stick: options.use_left_stick,
            stick_threshold: options.stick_threshold,
            repeat_delay_seconds: options.repeat_delay_seconds,
            repeat_interval_seconds: options.repeat_interval_seconds,
            drag_speed: options.drag_speed,
            wrap: options.wrap,
            cross_axis_weight: options.cross_axis_weight,
            listener_priority: options.listener_priority,
            has_override: true,
        };
        let handle = NavOverrideHandle::new(move |targets, current, from, direction| {
            let direction = match direction {
                0 => NavDirection::Up,
                1 => NavDirection::Down,
                2 => NavDirection::Left,
                _ => NavDirection::Right,
            };
            match decide(targets, current, from, direction) {
                NavDecision::Default => ffi::NavDecisionBridge { kind: 0, key: 0 },
                NavDecision::GoTo(key) => ffi::NavDecisionBridge { kind: 1, key },
                NavDecision::Stay => ffi::NavDecisionBridge { kind: 2, key: 0 },
            }
        });
        Navigation { id: ffi::input_nav_create(self.engine.view_mut(), &bridge, Box::new(handle)) }
    }
}
