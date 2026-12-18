//! The engine's input event bus (`Engine/InputEvents.hpp`): listeners, pointer capture, state queries, injection, and controller navigation of the screen UI.
//!
//! Listeners are Rust closures: the engine calls [`input_listener_call`] with each matching event, on the thread that dispatched it, and the closure
//! returns whether it consumed the event. Everything is process-engine scoped through `EngineView`, like the rest of the shims.

#[cxx::bridge(namespace = "sturdy_rs::input_events")]
pub mod ffi {
    /// A device or joint pose in world space.
    #[derive(Debug, Clone, Copy, Default)]
    struct PoseBridge {
        position: [f32; 3],
        /// x, y, z, w.
        orientation: [f32; 4],
        linear_velocity: [f32; 3],
        angular_velocity: [f32; 3],
        position_valid: bool,
        orientation_valid: bool,
        tracked: bool,
        confidence: f32,
    }

    /// One input event; only the fields of its kind mean anything. `kind` is an `InputEventType` ordinal, `trust` 0 hardware / 1 synthetic,
    /// `device_kind` an `InputDeviceKind` ordinal, `pointer_type` a `PointerType` ordinal, `button` a `MouseButton` ordinal.
    #[derive(Debug, Clone, Default)]
    struct InputEventBridge {
        kind: u16,
        trust: u8,
        cancelled: bool,
        repeat: bool,
        derived: bool,
        primary: bool,
        has_ray: bool,
        timestamp_ns: u64,
        sequence: u64,
        window: u64,
        device_kind: u8,
        device_id: u32,
        key: i32,
        scancode: i32,
        modifiers: u32,
        text: String,
        composition_cursor: i32,
        composition_selection: i32,
        pointer_id: u32,
        pointer_type: u8,
        button: u8,
        buttons: u32,
        click_count: u8,
        position: [f32; 2],
        delta: [f32; 2],
        pressure: f32,
        tilt: [f32; 2],
        twist: f32,
        contact_size: [f32; 2],
        wheel: [f32; 2],
        ray_origin: [f32; 3],
        ray_direction: [f32; 3],
        velocity: [f32; 2],
        scale: f32,
        scale_delta: f32,
        rotation: f32,
        rotation_delta: f32,
        taps: u32,
        fingers: u32,
        control: u32,
        value: f32,
        raw_value: f32,
        hand: u8,
        pose: PoseBridge,
        joints: Vec<PoseBridge>,
        window_size: [f32; 2],
        custom_kind: u32,
        payload: Vec<u8>,
        target_owner: u64,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct ListenerOptionsBridge {
        priority: i32,
        capture_phase: bool,
        once: bool,
        device_kind: u8,
        device_id: u32,
        /// 0 = any window.
        window: u64,
        ignore_hardware: bool,
        ignore_synthetic: bool,
        context: u32,
        owner: u64,
        ignore_capture: bool,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct PointerInfoBridge {
        id: u32,
        pointer_type: u8,
        device_kind: u8,
        device_id: u32,
        position: [f32; 2],
        buttons: u32,
        active: bool,
        primary: bool,
        inside_window: bool,
        pressure: f32,
        capture_owner: u64,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct NavOptionsBridge {
        enabled: bool,
        use_left_stick: bool,
        stick_threshold: f32,
        repeat_delay_seconds: f32,
        repeat_interval_seconds: f32,
        drag_speed: f32,
        wrap: bool,
        cross_axis_weight: f32,
        listener_priority: i32,
        has_override: bool,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct NavTargetBridge {
        key: u32,
        position: [f32; 2],
        size: [f32; 2],
    }

    /// `kind`: 0 let the engine pick, 1 go to `key`, 2 stay.
    #[derive(Debug, Clone, Copy, Default)]
    struct NavDecisionBridge {
        kind: u8,
        key: u32,
    }

    extern "Rust" {
        type ListenerHandle;
        type NavOverrideHandle;

        /// Called for each event a listener hears; returns whether it consumed it.
        fn input_listener_call(handle: &ListenerHandle, event: &InputEventBridge) -> bool;
        /// Asked where a navigation push goes: `direction` is 0 up, 1 down, 2 left, 3 right.
        fn input_nav_override_call(
            handle: &NavOverrideHandle,
            targets: &[NavTargetBridge],
            has_current: bool,
            current: u32,
            from: [f32; 2],
            direction: u8,
        ) -> NavDecisionBridge;
    }

    unsafe extern "C++" {
        include!("sturdy_rs/shim.hpp");
        include!("sturdy_rs/input_events.hpp");

        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;

        /// Registers a listener for `types` (`InputEventType` ordinals; empty = every type). Returns its id.
        fn input_listener_add(engine: Pin<&mut EngineView>, types: &[u16], options: &ListenerOptionsBridge, handle: Box<ListenerHandle>) -> u64;
        fn input_listener_remove(engine: Pin<&mut EngineView>, id: u64) -> bool;
        fn input_owner_new(engine: Pin<&mut EngineView>) -> u64;
        fn input_owner_remove(engine: Pin<&mut EngineView>, owner: u64);
        fn input_context_create(engine: Pin<&mut EngineView>, name: &str, priority: i32, modal: bool, active: bool) -> u32;
        fn input_context_set_active(engine: Pin<&mut EngineView>, context: u32, active: bool);
        fn input_context_destroy(engine: Pin<&mut EngineView>, context: u32);
        fn input_pointer_capture(engine: Pin<&mut EngineView>, pointer_id: u32, owner: u64) -> bool;
        fn input_pointer_release(engine: Pin<&mut EngineView>, pointer_id: u32, owner: u64) -> bool;
        fn input_pointer_capture_owner(engine: &EngineView, pointer_id: u32) -> u64;
        /// Dispatches with the event's own trust (a device backend); `inject` marks it synthetic.
        fn input_publish(engine: Pin<&mut EngineView>, event: &InputEventBridge) -> bool;
        fn input_inject(engine: Pin<&mut EngineView>, event: &InputEventBridge) -> bool;

        fn input_state_key_down(engine: &EngineView, key: i32) -> bool;
        fn input_state_scancode_down(engine: &EngineView, scancode: i32) -> bool;
        fn input_state_controller_button_down(engine: &EngineView, controller: u32, button: u32) -> bool;
        fn input_state_controller_button_pressed(engine: &EngineView, controller: u32, button: u32) -> bool;
        fn input_state_controller_button_released(engine: &EngineView, controller: u32, button: u32) -> bool;
        fn input_state_controller_axis(engine: &EngineView, controller: u32, axis: u32) -> f32;
        fn input_state_pointer(engine: &EngineView, pointer_id: u32, out: &mut PointerInfoBridge) -> bool;
        fn input_state_pointer_ids(engine: &EngineView) -> Vec<u32>;
        /// `[device kind ordinal, device id]` of the newest event.
        fn input_state_last_device(engine: &EngineView) -> [u32; 2];
        fn input_state_events_dispatched(engine: &EngineView) -> u64;

        fn input_nav_create(engine: Pin<&mut EngineView>, options: &NavOptionsBridge, override_move: Box<NavOverrideHandle>) -> u64;
        fn input_nav_destroy(engine: Pin<&mut EngineView>, navigation: u64);
        fn input_nav_set_enabled(engine: Pin<&mut EngineView>, navigation: u64, enabled: bool);
        fn input_nav_move(engine: Pin<&mut EngineView>, navigation: u64, direction: u8) -> bool;
        fn input_nav_activate(engine: Pin<&mut EngineView>, navigation: u64, down: bool);
        /// `[has current (0/1), the control's key]`.
        fn input_nav_current(engine: &EngineView, navigation: u64) -> [u32; 2];
    }
}

use ffi::{InputEventBridge, NavDecisionBridge, NavTargetBridge};

/// Listener closure stored on the Rust side; the engine calls back through [`input_listener_call`].
pub struct ListenerHandle {
    callback: Box<dyn Fn(&InputEventBridge) -> bool + Send + Sync>,
}

impl ListenerHandle {
    pub fn new(callback: impl Fn(&InputEventBridge) -> bool + Send + Sync + 'static) -> Self {
        Self { callback: Box::new(callback) }
    }
}

fn input_listener_call(handle: &ListenerHandle, event: &InputEventBridge) -> bool {
    // A panic must not unwind into the engine's dispatch.
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| (handle.callback)(event))).unwrap_or(false)
}

/// The application's rule for navigation pushes.
pub struct NavOverrideHandle {
    callback: Option<Box<dyn Fn(&[NavTargetBridge], Option<u32>, [f32; 2], u8) -> NavDecisionBridge + Send + Sync>>,
}

impl NavOverrideHandle {
    pub fn none() -> Self {
        Self { callback: None }
    }
    pub fn new(callback: impl Fn(&[NavTargetBridge], Option<u32>, [f32; 2], u8) -> NavDecisionBridge + Send + Sync + 'static) -> Self {
        Self { callback: Some(Box::new(callback)) }
    }
}

fn input_nav_override_call(
    handle: &NavOverrideHandle,
    targets: &[NavTargetBridge],
    has_current: bool,
    current: u32,
    from: [f32; 2],
    direction: u8,
) -> NavDecisionBridge {
    match &handle.callback {
        Some(callback) => std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| callback(targets, has_current.then_some(current), from, direction)))
            .unwrap_or_default(),
        None => NavDecisionBridge::default(),
    }
}
