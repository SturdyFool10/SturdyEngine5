use sturdy_sys::window::ffi as window_ffi;
use sturdy_sys::{ffi, EngineView};

use crate::gamepad::{GamepadEvent, GamepadState};
use crate::Engine;
use crate::keys::Key;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[repr(u8)]
pub enum MouseButton {
    Left = 1,
    Middle = 2,
    Right = 3,
    Extra1 = 4,
    Extra2 = 5,
    Extra3 = 6,
    Extra4 = 7,
}

/// Keyboard modifiers: Shift, Control, Alt and Super held (either side, and which side where the provider says), AltGr, and the CapsLock,
/// NumLock and ScrollLock locks. The locks are whether they are *on*, not whether the key is held, so `caps_lock` stays true while no key is
/// down. The same from every window provider.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Modifiers {
    pub shift: bool,
    pub control: bool,
    pub alt: bool,
    /// The Super/Windows/Command key.
    pub super_key: bool,
    pub caps_lock: bool,
    pub num_lock: bool,
    /// Scroll Lock is on (SDL only).
    pub scroll_lock: bool,
    /// The layout's third-level key; on most keyboards the right Alt (SDL only).
    pub alt_gr: bool,
    /// Which side, where the provider says (SDL does; GLFW does not, and these stay false).
    pub shift_left: bool,
    pub shift_right: bool,
    pub control_left: bool,
    pub control_right: bool,
    pub alt_left: bool,
    pub alt_right: bool,
    pub super_left: bool,
    pub super_right: bool,
}

impl Modifiers {
    /// From the engine's `KeyModifiers` bits (the same as the C ABI's `STURDY_KEY_MOD_*`).
    pub fn from_bits(bits: u32) -> Self {
        Self {
            shift: bits & (1 << 0) != 0,
            control: bits & (1 << 1) != 0,
            alt: bits & (1 << 2) != 0,
            super_key: bits & (1 << 3) != 0,
            caps_lock: bits & (1 << 4) != 0,
            num_lock: bits & (1 << 5) != 0,
            shift_left: bits & (1 << 6) != 0,
            shift_right: bits & (1 << 7) != 0,
            control_left: bits & (1 << 8) != 0,
            control_right: bits & (1 << 9) != 0,
            alt_left: bits & (1 << 10) != 0,
            alt_right: bits & (1 << 11) != 0,
            super_left: bits & (1 << 12) != 0,
            super_right: bits & (1 << 13) != 0,
            alt_gr: bits & (1 << 14) != 0,
            scroll_lock: bits & (1 << 15) != 0,
        }
    }
}

/// One key press, release or repeat, with the modifiers at that moment: "Ctrl+Shift+S" is one event with `modifiers.control` and
/// `modifiers.shift` set.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct KeyEvent {
    /// The engine's key code (the value [`Key::code`] gives).
    pub key_code: i32,
    /// The provider's character keycode and physical scancode.
    pub key: i32,
    pub scancode: i32,
    pub modifiers: Modifiers,
    pub pressed: bool,
    pub repeat: bool,
    /// The keyboard that produced it, 0 when the provider does not say.
    pub device: u32,
    pub timestamp_ns: u64,
}

/// The modifier state straight from the window system, with no engine: `None` until a window provider has started it (the GLFW provider cannot
/// be asked; its key events still carry Caps Lock and Num Lock).
pub fn live_modifiers() -> Option<Modifiers> {
    let r = window_ffi::input_live_modifiers();
    r.available.then(|| Modifiers::from_bits(r.bits))
}

// The input settings change engine state, so they are on `Engine` (which owns the mutable view); `Input` stays a read-only, `Copy` view of this tick.
impl Engine<'_> {
    /// Sets the thresholds the gesture recognizer uses (see [`Input::gesture_config`]).
    pub fn set_gesture_config(&mut self, config: crate::input_devices::GestureConfig) {
        window_ffi::input_set_gesture_config(self.view_mut(), &config.to_bridge());
    }

    /// Reads gyroscopes and accelerometers each tick and fuses them (off by default).
    pub fn set_gamepad_motion_enabled(&mut self, enabled: bool) {
        window_ffi::input_set_gamepad_motion_enabled(self.view_mut(), enabled);
    }

    /// Connects to Steam Input when the Steam client is there; returns whether it is.
    pub fn set_steam_input_enabled(&mut self, enabled: bool) -> bool {
        window_ffi::input_set_steam_input_enabled(self.view_mut(), enabled)
    }
}

/// Read-only view of this tick's keyboard and mouse state.
#[derive(Clone, Copy)]
pub struct Input<'a> {
    view: &'a EngineView,
}

impl<'a> Input<'a> {
    pub(crate) fn new(view: &'a EngineView) -> Self {
        Self { view }
    }

    pub fn key_down(&self, key: Key) -> bool {
        ffi::input_key_down(self.view, key.code())
    }
    pub fn key_just_pressed(&self, key: Key) -> bool {
        ffi::input_key_just_pressed(self.view, key.code())
    }
    pub fn key_just_released(&self, key: Key) -> bool {
        ffi::input_key_just_released(self.view, key.code())
    }

    pub fn mouse_down(&self, button: MouseButton) -> bool {
        ffi::input_mouse_down(self.view, button as u8)
    }
    pub fn mouse_just_pressed(&self, button: MouseButton) -> bool {
        ffi::input_mouse_just_pressed(self.view, button as u8)
    }
    pub fn mouse_just_released(&self, button: MouseButton) -> bool {
        ffi::input_mouse_just_released(self.view, button as u8)
    }

    /// Cursor position in window pixels.
    pub fn mouse_position(&self) -> glam::Vec2 {
        ffi::input_mouse_position(self.view).into()
    }
    pub fn mouse_delta(&self) -> glam::Vec2 {
        ffi::input_mouse_delta(self.view).into()
    }
    pub fn wheel_delta(&self) -> glam::Vec2 {
        ffi::input_wheel_delta(self.view).into()
    }

    /// The keyboard modifiers and locks this tick.
    pub fn modifiers(&self) -> Modifiers {
        Modifiers::from_bits(ffi::input_modifiers(self.view))
    }

    /// Caps Lock is on (not "the key is held down").
    pub fn caps_lock(&self) -> bool {
        self.modifiers().caps_lock
    }

    /// Num Lock is on.
    pub fn num_lock(&self) -> bool {
        self.modifiers().num_lock
    }

    /// Scroll Lock is on (SDL only).
    pub fn scroll_lock(&self) -> bool {
        self.modifiers().scroll_lock
    }

    /// This tick's key events, oldest first, each with the modifiers at that moment.
    pub fn key_events(&self) -> Vec<KeyEvent> {
        window_ffi::input_key_events(self.view)
            .into_iter()
            .map(|e| KeyEvent {
                key_code: e.key_code,
                key: e.key,
                scancode: e.scancode,
                modifiers: Modifiers::from_bits(e.modifiers),
                pressed: e.pressed,
                repeat: e.repeat,
                device: e.device,
                timestamp_ns: e.timestamp_ns,
            })
            .collect()
    }

    /// Text typed this tick (after IME composition), as UTF-8.
    pub fn text(&self) -> String {
        ffi::input_text_this_tick(self.view)
    }

    /// Every finger on a touch screen or pad this tick. A lifted finger is listed for the tick it lifted in, then
    /// disappears. Needs a window provider that delivers touch ([`WindowFeature::TouchInput`](crate::window::WindowFeature)).
    pub fn touches(&self) -> Vec<TouchPoint> {
        window_ffi::input_touches(self.view)
            .into_iter()
            .map(|t| TouchPoint {
                window_id: t.window,
                device: t.device,
                finger: t.finger,
                position: glam::Vec2::new(t.x, t.y),
                delta: glam::Vec2::new(t.dx, t.dy),
                pressure: t.pressure,
                down: t.down,
                just_pressed: t.just_pressed,
                just_released: t.just_released,
                cancelled: t.cancelled,
                surface: crate::input_devices::TouchSurface::from_ordinal(t.surface),
            })
            .collect()
    }

    /// What the player used last (keyboard, mouse, touch, pen or a gamepad with the glyphs to show for it).
    pub fn last_input(&self) -> crate::input_devices::LastInput {
        crate::input_devices::LastInput::from_bridge(window_ffi::input_last(self.view))
    }

    /// Gestures recognized on touchscreen fingers this tick (taps, long presses, pans, swipes, pinches, twists). A trackpad's fingers never
    /// make them.
    pub fn gestures(&self) -> Vec<crate::input_devices::Gesture> {
        window_ffi::input_gestures(self.view).into_iter().map(crate::input_devices::Gesture::from_bridge).collect()
    }

    /// The thresholds the gesture recognizer uses.
    pub fn gesture_config(&self) -> crate::input_devices::GestureConfig {
        crate::input_devices::GestureConfig::from_bridge(window_ffi::input_gesture_config(self.view))
    }

    /// Every pen in range this tick (and the ones that left it this tick). Needs a window provider that delivers pens
    /// ([`WindowFeature::PenInput`](crate::window::WindowFeature)).
    pub fn pens(&self) -> Vec<PenPoint> {
        window_ffi::input_pens(self.view)
            .into_iter()
            .map(|p| PenPoint {
                window_id: p.window,
                pen: p.pen,
                position: glam::Vec2::new(p.x, p.y),
                in_range: p.in_range,
                down: p.down,
                eraser: p.eraser,
                just_down: p.just_down,
                just_up: p.just_up,
                pressure: p.pressure,
                tilt: glam::Vec2::new(p.x_tilt, p.y_tilt),
                distance: p.distance,
                rotation: p.rotation,
                slider: p.slider,
                tangential_pressure: p.tangential_pressure,
                buttons: p.buttons,
            })
            .collect()
    }

    /// Every mapped gamepad as it is this tick. Empty until [`Engine::set_gamepads_enabled`] is turned on.
    pub fn gamepads(&self) -> Vec<GamepadFrame> {
        window_ffi::input_gamepads(self.view)
            .into_iter()
            .map(|f| GamepadFrame {
                id: f.id,
                state: GamepadState { buttons: f.buttons, axes: f.axes },
                pressed_this_tick: f.pressed_this_tick,
                released_this_tick: f.released_this_tick,
            })
            .collect()
    }

    /// The frame of gamepad `id`, or `None` when it is not connected (or not a mapped gamepad).
    pub fn gamepad(&self, id: u32) -> Option<GamepadFrame> {
        self.gamepads().into_iter().find(|frame| frame.id == id)
    }

    /// Gamepads plugged or unplugged since the previous tick.
    pub fn gamepad_events(&self) -> Vec<GamepadEvent> {
        window_ffi::input_gamepad_events(self.view)
            .into_iter()
            .map(|e| if e.kind == 0 { GamepadEvent::Connected(e.id) } else { GamepadEvent::Disconnected(e.id) })
            .collect()
    }
}

impl crate::Engine<'_> {
    /// Starts (or stops) sampling gamepads every tick. Off by default, because sampling starts the joystick subsystem.
    pub fn set_gamepads_enabled(&mut self, enabled: bool) {
        window_ffi::input_set_gamepads_enabled(self.view_mut(), enabled);
    }
}

/// One finger. Positions are in window coordinates.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TouchPoint {
    pub window_id: u64,
    pub device: u64,
    pub finger: u64,
    pub position: glam::Vec2,
    /// Movement since the previous tick.
    pub delta: glam::Vec2,
    pub pressure: f32,
    pub down: bool,
    pub just_pressed: bool,
    pub just_released: bool,
    /// The system took the touch away (a palm, a gesture): treat it as released without activating anything.
    pub cancelled: bool,
    /// What the finger is on: a touchscreen (its position is a point in the window) or a trackpad (it is not).
    pub surface: crate::input_devices::TouchSurface,
}

/// One pen. Positions are in window coordinates.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PenPoint {
    pub window_id: u64,
    pub pen: u32,
    pub position: glam::Vec2,
    pub in_range: bool,
    /// The tip is on the surface.
    pub down: bool,
    /// The eraser end is in use.
    pub eraser: bool,
    pub just_down: bool,
    pub just_up: bool,
    /// 0 to 1.
    pub pressure: f32,
    /// Tilt in degrees (x, y).
    pub tilt: glam::Vec2,
    /// Hover distance, 0 to 1.
    pub distance: f32,
    /// Barrel rotation in degrees.
    pub rotation: f32,
    pub slider: f32,
    pub tangential_pressure: f32,
    /// Bit `n` is barrel button `n + 1`.
    pub buttons: u32,
}

/// One mapped gamepad as it is this tick.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct GamepadFrame {
    pub id: u32,
    pub state: GamepadState,
    /// Buttons that went down / up since the previous tick (bit `n` is [`Button`](crate::gamepad::Button) `n`).
    pub pressed_this_tick: u32,
    pub released_this_tick: u32,
}

impl GamepadFrame {
    pub fn down(&self, button: crate::gamepad::Button) -> bool {
        self.state.down(button)
    }
    pub fn just_pressed(&self, button: crate::gamepad::Button) -> bool {
        (self.pressed_this_tick >> button as u32) & 1 != 0
    }
    pub fn just_released(&self, button: crate::gamepad::Button) -> bool {
        (self.released_this_tick >> button as u32) & 1 != 0
    }
    pub fn axis(&self, axis: crate::gamepad::Axis) -> f32 {
        self.state.axis(axis)
    }
}
