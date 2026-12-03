//! Asking the machine what input hardware it has, which brand of controller a pad is (for button glyphs), what the player used last, and
//! touch gestures.
//!
//! ```ignore
//! use sturdy::gamepad;
//! use sturdy::input_devices::{controller_identity, glyph_id};
//!
//! let pad = gamepad::list()?[0].id;
//! let who = controller_identity(pad);
//! // "playstation_5/cross": the app maps this to its own art.
//! let art = glyph_id(who.glyphs, gamepad::Button::South);
//! ```
//!
//! Written without being built (see `plans/controllers.md`).

use sturdy_sys::window::ffi;

use crate::gamepad::{Axis, Button, Family};

// -- Which controller it is --------------------------------------------------------------------------------------------

/// The maker of a controller.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Brand {
    Unknown,
    Microsoft,
    Sony,
    Nintendo,
    Valve,
    EightBitDo,
    Logitech,
    Razer,
    PowerA,
    Hori,
    Pdp,
    MadCatz,
    Thrustmaster,
    Google,
    Amazon,
    GameSir,
    Hyperkin,
    Other,
}

/// The button glyphs a pad's buttons are drawn with.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum GlyphSet {
    /// No better match: the Xbox layout.
    Generic = 0,
    Xbox360,
    XboxOne,
    XboxSeries,
    PlayStation3,
    PlayStation4,
    PlayStation5,
    SwitchPro,
    JoyCon,
    GameCube,
    SteamController,
    SteamDeck,
    Stadia,
    Luna,
}

/// Where the four face buttons put their labels: the bottom one is A on Xbox, Cross on PlayStation, B on Nintendo.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FaceLayout {
    Xbox,
    PlayStation,
    Nintendo,
}

/// How sure [`controller_identity`] is, best first.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum Confidence {
    Guess,
    Vendor,
    Name,
    Exact,
}

/// The closest match for a controller: not a promise, `confidence` says how sure it is.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ControllerIdentity {
    pub brand: Brand,
    pub glyphs: GlyphSet,
    pub family: Family,
    pub layout: FaceLayout,
    pub confidence: Confidence,
    pub vendor: u16,
    pub product: u16,
    /// The pad presents as another brand's (an 8BitDo in Switch mode): `brand` is still the maker, `glyphs` what it presents as.
    pub emulates: bool,
    pub brand_name: String,
    /// "DualSense", "Xbox Series controller", ...; empty when the model is not known.
    pub model: String,
    /// Which ids or name matched.
    pub reason: String,
}

fn brand_from(ordinal: u8) -> Brand {
    match ordinal {
        1 => Brand::Microsoft,
        2 => Brand::Sony,
        3 => Brand::Nintendo,
        4 => Brand::Valve,
        5 => Brand::EightBitDo,
        6 => Brand::Logitech,
        7 => Brand::Razer,
        8 => Brand::PowerA,
        9 => Brand::Hori,
        10 => Brand::Pdp,
        11 => Brand::MadCatz,
        12 => Brand::Thrustmaster,
        13 => Brand::Google,
        14 => Brand::Amazon,
        15 => Brand::GameSir,
        16 => Brand::Hyperkin,
        17 => Brand::Other,
        _ => Brand::Unknown,
    }
}

fn glyphs_from(ordinal: u8) -> GlyphSet {
    match ordinal {
        1 => GlyphSet::Xbox360,
        2 => GlyphSet::XboxOne,
        3 => GlyphSet::XboxSeries,
        4 => GlyphSet::PlayStation3,
        5 => GlyphSet::PlayStation4,
        6 => GlyphSet::PlayStation5,
        7 => GlyphSet::SwitchPro,
        8 => GlyphSet::JoyCon,
        9 => GlyphSet::GameCube,
        10 => GlyphSet::SteamController,
        11 => GlyphSet::SteamDeck,
        12 => GlyphSet::Stadia,
        13 => GlyphSet::Luna,
        _ => GlyphSet::Generic,
    }
}

fn family_from(ordinal: u8) -> Family {
    match ordinal {
        1 => Family::Xbox,
        2 => Family::PlayStation,
        3 => Family::Nintendo,
        4 => Family::Steam,
        5 => Family::Generic,
        _ => Family::Unknown,
    }
}

fn layout_from(ordinal: u8) -> FaceLayout {
    match ordinal {
        1 => FaceLayout::PlayStation,
        2 => FaceLayout::Nintendo,
        _ => FaceLayout::Xbox,
    }
}

fn identity_from(b: ffi::GamepadIdentityBridge) -> ControllerIdentity {
    ControllerIdentity {
        brand: brand_from(b.brand),
        glyphs: glyphs_from(b.glyphs),
        family: family_from(b.family),
        layout: layout_from(b.layout),
        confidence: match b.confidence {
            1 => Confidence::Vendor,
            2 => Confidence::Name,
            3 => Confidence::Exact,
            _ => Confidence::Guess,
        },
        vendor: b.vendor,
        product: b.product,
        emulates: b.emulates,
        brand_name: b.brand_name,
        model: b.model,
        reason: b.reason,
    }
}

/// Which brand a connected pad is and which glyphs to draw its buttons with. A pad that is not connected is `Brand::Unknown` with generic
/// glyphs and `Confidence::Guess`.
pub fn controller_identity(id: u32) -> ControllerIdentity {
    identity_from(ffi::gamepad_identity(id))
}

/// The same for a pad described by its ids, name and kind, with no device needed.
pub fn identify_controller(vendor: u16, product: u16, name: &str, kind: crate::gamepad::DeviceKind) -> ControllerIdentity {
    identity_from(ffi::gamepad_identify(vendor, product, name, crate::gamepad::kind_ordinal_public(kind)))
}

/// A stable asset name for one glyph of a set: "playstation_5/cross", "xbox_series/a", "switch_pro/b", "steam_deck/l4".
pub fn glyph_id(glyphs: GlyphSet, button: Button) -> String {
    ffi::gamepad_glyph_button_id(glyphs as u8, button as u8)
}

pub fn glyph_axis_id(glyphs: GlyphSet, axis: Axis) -> String {
    ffi::gamepad_glyph_axis_id(glyphs as u8, axis as u8)
}

// -- Hardware ------------------------------------------------------------------------------------------------------------

/// What kind of surface a touch comes from.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum TouchSurface {
    #[default]
    Unknown,
    /// A touchscreen: a finger's position is a point in the window.
    Touchscreen,
    /// A trackpad reporting absolute positions on the pad.
    TrackpadAbsolute,
    /// A trackpad that moves the cursor.
    TrackpadRelative,
}

impl TouchSurface {
    pub(crate) fn from_ordinal(ordinal: u8) -> Self {
        match ordinal {
            1 => Self::Touchscreen,
            2 => Self::TrackpadAbsolute,
            3 => Self::TrackpadRelative,
            _ => Self::Unknown,
        }
    }
}

/// Which service describes a device. SDL's keyboards and mice are the ones events name as their source; GameInput's are described in more
/// detail and can be read raw, but their ids are GameInput's own (0x80000000 and up), so one physical keyboard can appear once from each.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Source {
    Sdl,
    GameInput,
}

impl Source {
    fn from_ordinal(ordinal: u8) -> Self {
        if ordinal == 1 { Self::GameInput } else { Self::Sdl }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KeyboardInfo {
    /// The id keyboard events carry as their source (SDL's), or a GameInput id.
    pub id: u32,
    pub name: String,
    pub source: Source,
    pub vendor: u16,
    pub product: u16,
    /// GameInput only (0 when not told): keys, function keys, and how many can be held at once and still be told apart.
    pub key_count: u32,
    pub function_key_count: u32,
    pub max_simultaneous_keys: u32,
    /// 0 ANSI, 1 ISO, 2 Korean, 3 ABNT, 4 JIS, -1 unknown.
    pub layout_kind: i32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MouseInfo {
    pub id: u32,
    pub name: String,
    pub source: Source,
    pub vendor: u16,
    pub product: u16,
    /// GameInput only: buttons (up to 5), how often the mouse reports in Hz (0 when unknown), and which wheels it has.
    pub button_count: u32,
    pub sample_rate_hz: u32,
    pub has_wheel_x: bool,
    pub has_wheel_y: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TouchDeviceInfo {
    pub id: u64,
    pub name: String,
    pub surface: TouchSurface,
    /// Fingers on it right now.
    pub fingers: u32,
    pub source: Source,
    /// GameInput only: contacts the surface tracks, a touchpad's size in its own units, and the surface's index on its device.
    pub max_contacts: u32,
    pub width: u32,
    pub height: u32,
    pub surface_index: u32,
}

/// A key held down on a GameInput keyboard, raw.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RawKey {
    pub scan_code: u32,
    /// The character the key makes now (0 for none).
    pub code_point: u32,
    pub virtual_key: u8,
    pub dead_key: bool,
}

/// What a GameInput mouse did since the last call, raw and unaccelerated.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RawMouseSample {
    /// Bit n is mouse button n + 1 (left, right, middle, side 1, side 2); bits 5 and 6 are wheel tilt left and right.
    pub buttons: u32,
    pub delta_x: i64,
    pub delta_y: i64,
    pub wheel_x: i64,
    pub wheel_y: i64,
}

/// The keys held on a GameInput keyboard (empty for any other id). Reads the hardware directly, so it sees keys while the window is in the
/// background and every key of a gaming keyboard's rollover.
pub fn raw_keyboard_keys(keyboard_id: u32) -> Vec<RawKey> {
    ffi::input_raw_keyboard_keys(keyboard_id)
        .into_iter()
        .map(|k| RawKey { scan_code: k.scan_code, code_point: k.code_point, virtual_key: k.virtual_key, dead_key: k.dead_key })
        .collect()
}

/// The raw motion of a GameInput mouse since the last call (`None` for any other id), with no pointer acceleration, at the mouse's own
/// polling rate.
pub fn raw_mouse_sample(mouse_id: u32) -> Option<RawMouseSample> {
    let s = ffi::input_raw_mouse_sample(mouse_id);
    s.available.then_some(RawMouseSample { buttons: s.buttons, delta_x: s.delta_x, delta_y: s.delta_y, wheel_x: s.wheel_x, wheel_y: s.wheel_y })
}

/// How the player is most likely to play, from what is plugged in.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Scheme {
    None,
    KeyboardMouse,
    Touch,
    Gamepad,
    /// More than one of the above.
    Mixed,
}

/// Everything the machine says it has. Keyboards, mice and touch devices can be listed only once a window provider has started the
/// windowing system (`windowing_ready`); gamepads always can.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct InputHardware {
    pub keyboards: Vec<KeyboardInfo>,
    pub mice: Vec<MouseInfo>,
    pub touch_devices: Vec<TouchDeviceInfo>,
    pub gamepad_count: u32,
    pub has_keyboard: bool,
    pub has_mouse: bool,
    /// A touchscreen, as opposed to a trackpad.
    pub has_touchscreen: bool,
    pub has_trackpad: bool,
    pub has_gamepad: bool,
    pub has_motion_gamepad: bool,
    pub has_screen_keyboard: bool,
    pub windowing_ready: bool,
    pub scheme: Scheme,
}

/// Asks the machine what input hardware it has right now.
pub fn input_hardware() -> InputHardware {
    let h = ffi::input_hardware();
    InputHardware {
        keyboards: h
            .keyboards
            .into_iter()
            .map(|d| KeyboardInfo {
                id: d.id as u32,
                name: d.name,
                source: Source::from_ordinal(d.source),
                vendor: d.vendor,
                product: d.product,
                key_count: d.key_count,
                function_key_count: d.function_key_count,
                max_simultaneous_keys: d.max_simultaneous_keys,
                layout_kind: d.layout_kind,
            })
            .collect(),
        mice: h
            .mice
            .into_iter()
            .map(|d| MouseInfo {
                id: d.id as u32,
                name: d.name,
                source: Source::from_ordinal(d.source),
                vendor: d.vendor,
                product: d.product,
                button_count: d.button_count,
                sample_rate_hz: d.sample_rate_hz,
                has_wheel_x: d.has_wheel_x,
                has_wheel_y: d.has_wheel_y,
            })
            .collect(),
        touch_devices: h
            .touch_devices
            .into_iter()
            .map(|d| TouchDeviceInfo {
                id: d.id,
                name: d.name,
                surface: TouchSurface::from_ordinal(d.surface),
                fingers: d.fingers,
                source: Source::from_ordinal(d.source),
                max_contacts: d.max_contacts,
                width: d.width,
                height: d.height,
                surface_index: d.surface_index,
            })
            .collect(),
        gamepad_count: h.gamepad_count,
        has_keyboard: h.has_keyboard,
        has_mouse: h.has_mouse,
        has_touchscreen: h.has_touchscreen,
        has_trackpad: h.has_trackpad,
        has_gamepad: h.has_gamepad,
        has_motion_gamepad: h.has_motion_gamepad,
        has_screen_keyboard: h.has_screen_keyboard,
        windowing_ready: h.windowing_ready,
        scheme: match h.scheme {
            1 => Scheme::KeyboardMouse,
            2 => Scheme::Touch,
            3 => Scheme::Gamepad,
            4 => Scheme::Mixed,
            _ => Scheme::None,
        },
    }
}

/// What the key at a physical position is called on the player's layout ("Q" on QWERTY, "A" on AZERTY at the same place), for prompts like
/// "Press W to move". `scancode` is the key event's scancode.
pub fn key_name(scancode: i32) -> String {
    ffi::input_key_name(scancode)
}

/// The key's physical name, the same on every layout.
pub fn physical_key_name(scancode: i32) -> String {
    ffi::input_physical_key_name(scancode)
}

/// The name of a key by the character it makes.
pub fn keycode_name(keycode: i32) -> String {
    ffi::input_keycode_name(keycode)
}

// -- What the player is using ---------------------------------------------------------------------------------------------

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum InputKind {
    None,
    Keyboard,
    Mouse,
    Touch,
    Pen,
    Gamepad,
}

/// Where a tick's mouse events came from: the system turns a touch or a pen into mouse events, and a handler that reads touches itself wants
/// to ignore those.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MouseOrigin {
    Hardware,
    Touch,
    Pen,
}

/// What the player used last. Mouse events the system made from a touch or a pen count as touch or pen.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LastInput {
    pub kind: InputKind,
    /// The keyboard, mouse or gamepad id (0 when the source does not say).
    pub device: u32,
    /// Counts up each time the kind or device changes, so a UI can tell without remembering the last value.
    pub serial: u64,
    pub changed_this_tick: bool,
    pub mouse_origin: MouseOrigin,
    pub last_keyboard: u32,
    pub last_mouse: u32,
    /// When `kind` is [`InputKind::Gamepad`]: the glyphs to show for it, and its brand and layout.
    pub glyphs: GlyphSet,
    pub brand: Brand,
    pub layout: FaceLayout,
    pub family: Family,
}

impl LastInput {
    pub(crate) fn from_bridge(b: ffi::LastInputBridge) -> Self {
        Self {
            kind: match b.kind {
                1 => InputKind::Keyboard,
                2 => InputKind::Mouse,
                3 => InputKind::Touch,
                4 => InputKind::Pen,
                5 => InputKind::Gamepad,
                _ => InputKind::None,
            },
            device: b.device,
            serial: b.serial,
            changed_this_tick: b.changed,
            mouse_origin: match b.mouse_origin {
                1 => MouseOrigin::Touch,
                2 => MouseOrigin::Pen,
                _ => MouseOrigin::Hardware,
            },
            last_keyboard: b.last_keyboard,
            last_mouse: b.last_mouse,
            glyphs: glyphs_from(b.glyphs),
            brand: brand_from(b.brand),
            layout: layout_from(b.layout),
            family: family_from(b.family),
        }
    }
}

// -- Gestures -------------------------------------------------------------------------------------------------------------

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GestureKind {
    /// A quick touch that barely moved; `taps` counts consecutive ones (2 = double tap).
    Tap,
    LongPress,
    PanBegin,
    /// One finger dragging; `delta` is this tick's movement.
    Pan,
    PanEnd,
    /// A pan that ended fast; `velocity` is the speed it left at (pixels per second).
    Swipe,
    /// Two fingers apart or together; `scale` is the size now over the size when they went down.
    Pinch,
    /// Two fingers turning; `rotation` is the angle since they went down (radians).
    Rotate,
    TwoFingerTap,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Gesture {
    pub kind: GestureKind,
    /// Where: the finger, or the middle of two.
    pub position: glam::Vec2,
    pub delta: glam::Vec2,
    pub velocity: glam::Vec2,
    pub scale: f32,
    pub scale_delta: f32,
    pub rotation: f32,
    pub rotation_delta: f32,
    pub taps: u32,
    pub fingers: u32,
}

impl Gesture {
    pub(crate) fn from_bridge(b: ffi::GestureBridge) -> Self {
        Self {
            kind: match b.kind {
                1 => GestureKind::LongPress,
                2 => GestureKind::PanBegin,
                3 => GestureKind::Pan,
                4 => GestureKind::PanEnd,
                5 => GestureKind::Swipe,
                6 => GestureKind::Pinch,
                7 => GestureKind::Rotate,
                8 => GestureKind::TwoFingerTap,
                _ => GestureKind::Tap,
            },
            position: glam::Vec2::new(b.x, b.y),
            delta: glam::Vec2::new(b.dx, b.dy),
            velocity: glam::Vec2::new(b.vx, b.vy),
            scale: b.scale,
            scale_delta: b.scale_delta,
            rotation: b.rotation,
            rotation_delta: b.rotation_delta,
            taps: b.taps,
            fingers: b.fingers,
        }
    }
}

/// Thresholds of the gesture recognizer.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct GestureConfig {
    pub tap_max_distance: f32,
    pub tap_max_seconds: f32,
    pub multi_tap_seconds: f32,
    pub multi_tap_distance: f32,
    pub long_press_seconds: f32,
    pub pan_start_distance: f32,
    pub swipe_min_speed: f32,
    pub rotate_threshold: f32,
}

impl GestureConfig {
    pub(crate) fn from_bridge(b: ffi::GestureConfigBridge) -> Self {
        Self {
            tap_max_distance: b.tap_max_distance,
            tap_max_seconds: b.tap_max_seconds,
            multi_tap_seconds: b.multi_tap_seconds,
            multi_tap_distance: b.multi_tap_distance,
            long_press_seconds: b.long_press_seconds,
            pan_start_distance: b.pan_start_distance,
            swipe_min_speed: b.swipe_min_speed,
            rotate_threshold: b.rotate_threshold,
        }
    }

    pub(crate) fn to_bridge(self) -> ffi::GestureConfigBridge {
        ffi::GestureConfigBridge {
            tap_max_distance: self.tap_max_distance,
            tap_max_seconds: self.tap_max_seconds,
            multi_tap_seconds: self.multi_tap_seconds,
            multi_tap_distance: self.multi_tap_distance,
            long_press_seconds: self.long_press_seconds,
            pan_start_distance: self.pan_start_distance,
            swipe_min_speed: self.swipe_min_speed,
            rotate_threshold: self.rotate_threshold,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gamepad::DeviceKind;

    #[test]
    fn a_dualsense_is_identified_by_its_ids() {
        let who = identify_controller(0x054c, 0x0ce6, "DualSense Wireless Controller", DeviceKind::Ps5);
        assert_eq!(who.glyphs, GlyphSet::PlayStation5);
        assert_eq!(who.brand, Brand::Sony);
        assert_eq!(who.confidence, Confidence::Exact);
        assert_eq!(who.layout, FaceLayout::PlayStation);
        assert_eq!(glyph_id(who.glyphs, Button::South), "playstation_5/cross");
    }

    #[test]
    fn an_unknown_pad_is_a_guess() {
        let who = controller_identity(0xFFFF_FFF0);
        assert_eq!(who.brand, Brand::Unknown);
        assert_eq!(who.confidence, Confidence::Guess);
    }

    #[test]
    fn hardware_questions_answer_without_a_window() {
        let hardware = input_hardware();
        assert!(hardware.windowing_ready || hardware.keyboards.is_empty());
    }
}
