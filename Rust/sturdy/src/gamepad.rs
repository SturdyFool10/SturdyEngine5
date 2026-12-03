//! Gamepads and joysticks. They belong to the process, not to a window: they keep reporting while no window has focus,
//! and a program has the same pads whichever window provider (SDL3 or GLFW) draws its windows.
//!
//! A pad with a gamepad mapping ([`GamepadInfo::mapped`]) follows the standard layout read by [`state`]; any other
//! joystick (flight stick, wheel, pedals) is read raw with [`raw_state`]. Poll once per frame; [`take_events`] reports
//! pads being plugged and unplugged.

use sturdy_sys::window::ffi;

use crate::Error;

/// The standard gamepad layout's buttons; bit `n` of [`GamepadState::buttons`] is the button with value `n`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Button {
    South = 0,
    East,
    West,
    North,
    Back,
    Guide,
    Start,
    LeftStick,
    RightStick,
    LeftShoulder,
    RightShoulder,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    Misc1,
    RightPaddle1,
    LeftPaddle1,
    RightPaddle2,
    LeftPaddle2,
    Touchpad,
    Misc2,
    Misc3,
    Misc4,
    Misc5,
    Misc6,
}

/// The standard layout's axes: the sticks run -1 to 1, the triggers 0 to 1.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Axis {
    LeftX = 0,
    LeftY,
    RightX,
    RightY,
    LeftTrigger,
    RightTrigger,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DeviceKind {
    Unknown,
    Standard,
    Xbox360,
    XboxOne,
    Ps3,
    Ps4,
    Ps5,
    SwitchPro,
    JoyConLeft,
    JoyConRight,
    JoyConPair,
    GameCube,
    Steam,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Connection {
    Unknown,
    Wired,
    Wireless,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Sensor {
    Accelerometer = 0,
    Gyroscope = 1,
}

/// One connected device.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GamepadInfo {
    /// Stable while the device stays connected; pass it to the other functions.
    pub id: u32,
    pub name: String,
    pub kind: DeviceKind,
    pub vendor: u16,
    pub product: u16,
    pub connection: Connection,
    /// The player slot (0-based).
    pub player_index: Option<u32>,
    /// Follows the standard layout ([`state`]); false for a raw joystick ([`raw_state`]).
    pub mapped: bool,
    pub has_rumble: bool,
    pub has_trigger_rumble: bool,
    pub has_led: bool,
    pub has_accelerometer: bool,
    pub has_gyroscope: bool,
    pub has_touchpad: bool,
    /// `None` when the battery level is unknown.
    pub battery_percent: Option<u32>,
    pub charging: bool,
}

/// A mapped gamepad's current state.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct GamepadState {
    /// Bit `n` is the [`Button`] with value `n`.
    pub buttons: u32,
    pub axes: [f32; 6],
}

impl GamepadState {
    pub fn down(&self, button: Button) -> bool {
        (self.buttons >> button as u32) & 1 != 0
    }

    pub fn axis(&self, axis: Axis) -> f32 {
        self.axes[axis as usize]
    }
}

/// A device as the hardware reports it.
#[derive(Debug, Clone, PartialEq)]
pub struct RawState {
    /// -1 to 1.
    pub axes: Vec<f32>,
    pub buttons: Vec<bool>,
    /// A bit set per hat: 1 up, 2 right, 4 down, 8 left.
    pub hats: Vec<u8>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GamepadEvent {
    Connected(u32),
    Disconnected(u32),
}

fn status(s: ffi::WindowStatus) -> Result<(), Error> {
    if s.ok { Ok(()) } else { Err(Error::new(s.error)) }
}

/// Every connected device (also starts the joystick subsystem on first use).
pub fn list() -> Result<Vec<GamepadInfo>, Error> {
    let mut error = String::new();
    let devices = ffi::gamepad_list(&mut error);
    if !error.is_empty() {
        return Err(Error::new(error));
    }
    Ok(devices
        .into_iter()
        .map(|d| GamepadInfo {
            id: d.id,
            name: d.name,
            kind: match d.kind {
                1 => DeviceKind::Standard,
                2 => DeviceKind::Xbox360,
                3 => DeviceKind::XboxOne,
                4 => DeviceKind::Ps3,
                5 => DeviceKind::Ps4,
                6 => DeviceKind::Ps5,
                7 => DeviceKind::SwitchPro,
                8 => DeviceKind::JoyConLeft,
                9 => DeviceKind::JoyConRight,
                10 => DeviceKind::JoyConPair,
                11 => DeviceKind::GameCube,
                12 => DeviceKind::Steam,
                _ => DeviceKind::Unknown,
            },
            vendor: d.vendor,
            product: d.product,
            connection: match d.connection {
                1 => Connection::Wired,
                2 => Connection::Wireless,
                _ => Connection::Unknown,
            },
            player_index: u32::try_from(d.player_index).ok(),
            mapped: d.mapped,
            has_rumble: d.has_rumble,
            has_trigger_rumble: d.has_trigger_rumble,
            has_led: d.has_led,
            has_accelerometer: d.has_accelerometer,
            has_gyroscope: d.has_gyroscope,
            has_touchpad: d.has_touchpad,
            battery_percent: u32::try_from(d.battery_percent).ok(),
            charging: d.charging,
        })
        .collect())
}

/// The current state of a mapped gamepad; `None` for an unknown or unmapped device.
pub fn state(id: u32) -> Option<GamepadState> {
    let s = ffi::gamepad_state(id);
    s.available.then_some(GamepadState { buttons: s.buttons, axes: s.axes })
}

/// A device as the hardware reports it; `None` for an unknown device.
pub fn raw_state(id: u32) -> Option<RawState> {
    let r = ffi::gamepad_raw_state(id);
    r.available.then(|| RawState { axes: r.axes, buttons: r.buttons.into_iter().map(|b| b != 0).collect(), hats: r.hats })
}

/// Devices connected or disconnected since the last call.
pub fn take_events() -> Vec<GamepadEvent> {
    ffi::gamepad_take_events()
        .into_iter()
        .map(|e| if e.kind == 0 { GamepadEvent::Connected(e.id) } else { GamepadEvent::Disconnected(e.id) })
        .collect()
}

/// Motor strengths are 0..=1; the rumble stops after `duration_ms`.
pub fn rumble(id: u32, low_frequency: f32, high_frequency: f32, duration_ms: u32) -> Result<(), Error> {
    status(ffi::gamepad_rumble(id, low_frequency, high_frequency, duration_ms))
}

/// The trigger motors some pads have (Xbox One).
pub fn rumble_triggers(id: u32, left: f32, right: f32, duration_ms: u32) -> Result<(), Error> {
    status(ffi::gamepad_rumble_triggers(id, left, right, duration_ms))
}

pub fn set_led(id: u32, red: u8, green: u8, blue: u8) -> Result<(), Error> {
    status(ffi::gamepad_set_led(id, red, green, blue))
}

pub fn set_player_index(id: u32, player_index: i32) -> Result<(), Error> {
    status(ffi::gamepad_set_player_index(id, player_index))
}

pub fn set_sensor_enabled(id: u32, sensor: Sensor, enabled: bool) -> Result<(), Error> {
    status(ffi::gamepad_set_sensor_enabled(id, sensor as u8, enabled))
}

/// x, y, z of an enabled sensor (m/s² for the accelerometer, rad/s for the gyroscope).
pub fn sensor(id: u32, sensor: Sensor) -> Result<[f32; 3], Error> {
    let r = ffi::gamepad_sensor(id, sensor as u8);
    if r.ok { Ok(r.xyz) } else { Err(Error::new("no such sensor, or it is not enabled")) }
}

// ---------------------------------------------------------------------------------------------------------------------
// Modern controller features: what a pad has, adaptive triggers (with a fallback for pads without them), touchpads, lights,
// button labels per pad family, mappings for any layout. The same calls on every platform and every pad.
// ---------------------------------------------------------------------------------------------------------------------

fn device_kind(kind: u8) -> DeviceKind {
    match kind {
        1 => DeviceKind::Standard,
        2 => DeviceKind::Xbox360,
        3 => DeviceKind::XboxOne,
        4 => DeviceKind::Ps3,
        5 => DeviceKind::Ps4,
        6 => DeviceKind::Ps5,
        7 => DeviceKind::SwitchPro,
        8 => DeviceKind::JoyConLeft,
        9 => DeviceKind::JoyConRight,
        10 => DeviceKind::JoyConPair,
        11 => DeviceKind::GameCube,
        12 => DeviceKind::Steam,
        _ => DeviceKind::Unknown,
    }
}

fn kind_ordinal(kind: DeviceKind) -> u8 {
    match kind {
        DeviceKind::Unknown => 0,
        DeviceKind::Standard => 1,
        DeviceKind::Xbox360 => 2,
        DeviceKind::XboxOne => 3,
        DeviceKind::Ps3 => 4,
        DeviceKind::Ps4 => 5,
        DeviceKind::Ps5 => 6,
        DeviceKind::SwitchPro => 7,
        DeviceKind::JoyConLeft => 8,
        DeviceKind::JoyConRight => 9,
        DeviceKind::JoyConPair => 10,
        DeviceKind::GameCube => 11,
        DeviceKind::Steam => 12,
    }
}

pub(crate) fn kind_ordinal_public(kind: DeviceKind) -> u8 {
    kind_ordinal(kind)
}

/// Who made the pad, as far as its buttons and glyphs go.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Family {
    Unknown,
    Xbox,
    PlayStation,
    Nintendo,
    Steam,
    Generic,
}

/// What a pad has. Read from the device, not guessed from its name.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Capabilities {
    pub family: Family,
    pub kind: DeviceKind,
    /// Bit `n` is the [`Button`] with value `n`: the buttons the pad really has.
    pub buttons_present: u32,
    pub rumble: bool,
    /// Motors in the triggers (Xbox One family).
    pub trigger_rumble: bool,
    /// Resistance motors in the triggers (DualSense family).
    pub adaptive_triggers: bool,
    pub hd_haptics: bool,
    pub rgb_led: bool,
    pub mono_led: bool,
    pub player_led: bool,
    pub player_led_count: u8,
    pub mic_led: bool,
    pub accelerometer: bool,
    pub gyroscope: bool,
    pub touchpad_count: u8,
    pub touchpad_fingers: u8,
    pub battery: bool,
    pub wireless: bool,
    /// Steam Input owns this pad (its output goes through Steam).
    pub steam_input: bool,
    pub firmware: u16,
    /// Which service delivers the pad's input.
    pub backend: Backend,
    /// Lights that can be colored separately, as [`LightingGroup`] bits (a pad with one lightbar has `LightingGroup::CENTER`).
    pub lighting_groups: u32,
    /// Motors [`play_haptic`] plays real waveforms on (GameInput pads).
    pub haptic_motors: u8,
}

/// The lights of a pad or keyboard that can be colored separately, as bits of [`Capabilities::lighting_groups`].
pub struct LightingGroup;

impl LightingGroup {
    pub const LEFT_STICK: u32 = 0x01;
    pub const RIGHT_STICK: u32 = 0x02;
    pub const DPAD: u32 = 0x04;
    pub const FACE_BUTTONS: u32 = 0x08;
    pub const CENTER: u32 = 0x10;
    pub const KEYBOARD_KEYS: u32 = 0x20;
    pub const LEFT_HEADSET: u32 = 0x40;
    pub const RIGHT_HEADSET: u32 = 0x80;
    pub const ALL: u32 = 0xFFFF_FFFF;
}

/// Colors the lights in `groups` (bits of [`LightingGroup`]); a pad with one lightbar takes the color whichever groups are named.
pub fn set_lighting(id: u32, groups: u32, red: u8, green: u8, blue: u8) -> Result<(), Error> {
    status(ffi::gamepad_set_lighting(id, groups, red, green, blue))
}

/// Gives the lights back to the system's own pattern (a pad with a single lightbar goes dark).
pub fn reset_lighting(id: u32) -> Result<(), Error> {
    status(ffi::gamepad_reset_lighting(id))
}

/// What sort of controller a device is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DeviceClass {
    Gamepad,
    Wheel,
    FlightStick,
    ArcadeStick,
    Throttle,
    Guitar,
    DrumKit,
    DancePad,
    Other,
}

/// What sort of controller `id` is ([`DeviceClass::Other`] for a device that is not connected).
pub fn device_class(id: u32) -> DeviceClass {
    match ffi::gamepad_device_class(id) {
        0 => DeviceClass::Gamepad,
        1 => DeviceClass::Wheel,
        2 => DeviceClass::FlightStick,
        3 => DeviceClass::ArcadeStick,
        4 => DeviceClass::Throttle,
        5 => DeviceClass::Guitar,
        6 => DeviceClass::DrumKit,
        7 => DeviceClass::DancePad,
        _ => DeviceClass::Other,
    }
}

/// Where a haptic motor is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HapticMotor {
    All,
    LeftGrip,
    RightGrip,
    LeftTrigger,
    RightTrigger,
}

/// How a haptic pulse was played.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HapticOutcome {
    /// A real waveform on the motor's own channel: the motor follows the frequency.
    Waveform,
    /// Mapped onto the rumble motors (low pitches to the heavy one, high to the light one).
    Rumble,
}

/// Plays a pulse on a haptic motor: `amplitude` 0..1, `frequency_hz` the pitch, for `duration_ms`. Pads whose service lets the engine play
/// waveforms on their motors (Xbox pads through GameInput) get the real thing; every other pad with rumble gets the closest thing its motors
/// can do. Fails only for an unknown pad or one with no motors at all.
pub fn play_haptic(id: u32, motor: HapticMotor, amplitude: f32, frequency_hz: f32, duration_ms: u32) -> Result<HapticOutcome, Error> {
    let r = ffi::gamepad_play_haptic(id, motor as u8, amplitude, frequency_hz, duration_ms);
    if !r.ok {
        return Err(Error::new(r.error));
    }
    Ok(if r.outcome == 0 { HapticOutcome::Waveform } else { HapticOutcome::Rumble })
}

pub fn stop_haptics(id: u32) {
    ffi::gamepad_stop_haptics(id);
}

/// Which service delivers a pad's input.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Backend {
    /// SDL, every platform.
    Sdl,
    /// SDL, with Steam Input's own output features layered on.
    SdlWithSteamInput,
    /// Windows GameInput, the engine's own backend: Xbox pads with impulse triggers, Guide and Share, background input.
    GameInput,
}

/// Windows GameInput, the engine's own backend for Xbox-class pads.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct GameInputStatus {
    /// The build has GameInput support (Windows, with `GameInput.h` found at configure time).
    pub built: bool,
    /// The service started: it is installed, and the engine is reading pads through it.
    pub running: bool,
    /// The GameInput API version (1 to 4) the engine was built against; 0 when the build has none.
    pub api_version: u32,
    /// Pads GameInput serves right now. Their ids are 0x8000_0000 and up and work with every function here.
    pub pad_count: u32,
}

/// Whether Windows GameInput is running. Asking starts the gamepad service.
pub fn game_input_status() -> GameInputStatus {
    let s = ffi::gamepad_game_input_status();
    GameInputStatus { built: s.built, running: s.running, api_version: s.api_version, pad_count: s.pad_count }
}

impl Capabilities {
    pub fn has_button(&self, button: Button) -> bool {
        (self.buttons_present >> button as u32) & 1 != 0
    }
}

/// What a pad has; `None` for a pad that is not connected.
pub fn capabilities(id: u32) -> Option<Capabilities> {
    let c = ffi::gamepad_capabilities(id);
    c.available.then(|| Capabilities {
        family: match c.family {
            1 => Family::Xbox,
            2 => Family::PlayStation,
            3 => Family::Nintendo,
            4 => Family::Steam,
            5 => Family::Generic,
            _ => Family::Unknown,
        },
        kind: device_kind(c.kind),
        buttons_present: c.buttons_present,
        rumble: c.rumble,
        trigger_rumble: c.trigger_rumble,
        adaptive_triggers: c.adaptive_triggers,
        hd_haptics: c.hd_haptics,
        rgb_led: c.rgb_led,
        mono_led: c.mono_led,
        player_led: c.player_led,
        player_led_count: c.player_led_count,
        mic_led: c.mic_led,
        accelerometer: c.accelerometer,
        gyroscope: c.gyroscope,
        touchpad_count: c.touchpad_count,
        touchpad_fingers: c.touchpad_fingers,
        battery: c.battery,
        wireless: c.wireless,
        steam_input: c.steam_input,
        firmware: c.firmware,
        backend: match c.backend {
            1 => Backend::SdlWithSteamInput,
            2 => Backend::GameInput,
            _ => Backend::Sdl,
        },
        lighting_groups: c.lighting_groups,
        haptic_motors: c.haptic_motors,
    })
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TriggerSide {
    Left,
    Right,
}

/// How a trigger's output was provided, best first.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TriggerOutcome {
    /// The pad's own adaptive trigger motor.
    Native,
    /// The trigger's impulse motor vibrating to suggest the effect (no resistance).
    EmulatedImpulse,
    /// The body motors rumbling to suggest it.
    EmulatedBody,
    /// No output possible; [`TriggerEffect::sample`] still reports the feel so gameplay can follow it.
    SoftwareOnly,
}

/// What a trigger does. The set is the DualSense's, the superset of what other pads can do.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum TriggerEffect {
    Off,
    /// Constant resistance from `position` (0..1 of the pull) to the end.
    Feedback { position: f32, strength: f32 },
    /// Resistance between `start` and `end`, then a click through, like a gun trigger.
    Weapon { start: f32, end: f32, strength: f32 },
    /// Vibration from `position` to the end; `frequency` in Hz.
    Vibration { position: f32, amplitude: f32, frequency: f32 },
    /// Resistance that builds between `start` and `end`, then snaps.
    Bow { start: f32, end: f32, strength: f32, snap: f32 },
    /// Two beats per stride, like hooves.
    Galloping { start: f32, end: f32, first_foot: f32, second_foot: f32, frequency: f32 },
    /// A fast alternation between two strengths, like a machine gun; `period` in seconds.
    Machine { start: f32, end: f32, strength_a: f32, strength_b: f32, frequency: f32, period: f32 },
    /// A resistance per tenth of the pull.
    MultiFeedback { strengths: [f32; 10] },
    /// Resistance changing linearly from `start_strength` at `start` to `end_strength` at `end`.
    Slope { start: f32, end: f32, start_strength: f32, end_strength: f32 },
    /// A vibration amplitude per tenth of the pull.
    MultiVibration { amplitudes: [f32; 10], frequency: f32 },
}

/// What a trigger effect feels like at one pull.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TriggerSample {
    /// 0..1: how hard the trigger pushes back (only a DualSense can do it; the value is reported for any pad).
    pub resistance: f32,
    pub vibration: f32,
    pub vibration_hz: f32,
    /// Past the effect's break point (a weapon's click, a bow's release).
    pub past_break: bool,
}

impl TriggerEffect {
    fn to_ffi(self) -> ffi::TriggerEffectBridge {
        let mut b = ffi::TriggerEffectBridge {
            kind: 0,
            position: 0.0,
            end_position: 1.0,
            strength: 1.0,
            start_strength: 0.0,
            snap_strength: 1.0,
            amplitude: 1.0,
            frequency: 40.0,
            period: 0.05,
            first_foot: 0.2,
            second_foot: 0.6,
            strengths: [0.0; 10],
            amplitudes: [0.0; 10],
        };
        match self {
            TriggerEffect::Off => {}
            TriggerEffect::Feedback { position, strength } => {
                b.kind = 1;
                b.position = position;
                b.strength = strength;
            }
            TriggerEffect::Weapon { start, end, strength } => {
                b.kind = 2;
                b.position = start;
                b.end_position = end;
                b.strength = strength;
            }
            TriggerEffect::Vibration { position, amplitude, frequency } => {
                b.kind = 3;
                b.position = position;
                b.amplitude = amplitude;
                b.frequency = frequency;
            }
            TriggerEffect::Bow { start, end, strength, snap } => {
                b.kind = 4;
                b.position = start;
                b.end_position = end;
                b.strength = strength;
                b.snap_strength = snap;
            }
            TriggerEffect::Galloping { start, end, first_foot, second_foot, frequency } => {
                b.kind = 5;
                b.position = start;
                b.end_position = end;
                b.first_foot = first_foot;
                b.second_foot = second_foot;
                b.frequency = frequency;
            }
            TriggerEffect::Machine { start, end, strength_a, strength_b, frequency, period } => {
                b.kind = 6;
                b.position = start;
                b.end_position = end;
                b.strength = strength_a;
                b.snap_strength = strength_b;
                b.frequency = frequency;
                b.period = period;
            }
            TriggerEffect::MultiFeedback { strengths } => {
                b.kind = 7;
                b.strengths = strengths;
            }
            TriggerEffect::Slope { start, end, start_strength, end_strength } => {
                b.kind = 8;
                b.position = start;
                b.end_position = end;
                b.start_strength = start_strength;
                b.strength = end_strength;
            }
            TriggerEffect::MultiVibration { amplitudes, frequency } => {
                b.kind = 9;
                b.amplitudes = amplitudes;
                b.frequency = frequency;
            }
        }
        b
    }

    /// What the effect feels like when the trigger is pulled `pull` (0..1) of the way, `time_s` seconds after it started: computed in
    /// software, the same for every pad.
    pub fn sample(self, pull: f32, time_s: f32) -> TriggerSample {
        let s = ffi::gamepad_sample_trigger_effect(&self.to_ffi(), pull, time_s);
        TriggerSample { resistance: s.resistance, vibration: s.vibration, vibration_hz: s.vibration_hz, past_break: s.past_break }
    }
}

/// Sets a trigger's feel on any pad and says how it was provided. A pad without adaptive triggers is driven from the trigger's pull each
/// frame while gamepads are enabled; only an unknown pad is an error.
pub fn set_trigger_effect(id: u32, side: TriggerSide, effect: TriggerEffect) -> Result<TriggerOutcome, Error> {
    let r = ffi::gamepad_set_trigger_effect(id, if side == TriggerSide::Left { 0 } else { 1 }, &effect.to_ffi());
    if !r.ok {
        return Err(Error::new(r.error));
    }
    Ok(match r.outcome {
        0 => TriggerOutcome::Native,
        1 => TriggerOutcome::EmulatedImpulse,
        2 => TriggerOutcome::EmulatedBody,
        _ => TriggerOutcome::SoftwareOnly,
    })
}

/// One finger on a pad's touchpad; x and y are 0..1 across it, (0, 0) at the top left.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TouchFinger {
    pub down: bool,
    pub x: f32,
    pub y: f32,
    pub pressure: f32,
}

/// The fingers on touchpad `touchpad` (usually 0); empty for a pad without one.
pub fn touchpad(id: u32, touchpad: u32) -> Vec<TouchFinger> {
    ffi::gamepad_touchpad(id, touchpad)
        .into_iter()
        .map(|f| TouchFinger { down: f.down, x: f.x, y: f.y, pressure: f.pressure })
        .collect()
}

/// The RGB lightbar (DualSense, DualShock 4, Steam pads).
pub fn set_lightbar(id: u32, red: u8, green: u8, blue: u8) -> Result<(), Error> {
    status(ffi::gamepad_set_lightbar(id, red, green, blue))
}

/// The player lights as a bitmask (bit 0 the first light); pads with one indicator show the lowest set bit.
pub fn set_player_lights(id: u32, mask: u8) -> Result<(), Error> {
    status(ffi::gamepad_set_player_lights(id, mask))
}

/// The microphone-mute light (DualSense): 0 off, 1 on, 2 pulsing.
pub fn set_mic_light(id: u32, mode: u8) -> Result<(), Error> {
    status(ffi::gamepad_set_mic_light(id, mode))
}

/// What a face button is printed as.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Label {
    Unknown,
    A,
    B,
    X,
    Y,
    Cross,
    Circle,
    Square,
    Triangle,
}

/// What `button` is printed as on a pad of `kind` (the pads' buttons are positional: [`Button::South`] is the bottom one, which a Nintendo
/// pad prints as B and a PlayStation pad as Cross).
pub fn button_label(kind: DeviceKind, button: Button) -> Label {
    match ffi::gamepad_button_label(kind_ordinal(kind), button as u8) {
        1 => Label::A,
        2 => Label::B,
        3 => Label::X,
        4 => Label::Y,
        5 => Label::Cross,
        6 => Label::Circle,
        7 => Label::Square,
        8 => Label::Triangle,
        _ => Label::Unknown,
    }
}

/// "A", "Cross", "View", "L1", "LB", ... for a button on a pad of `kind`.
pub fn button_name(kind: DeviceKind, button: Button) -> String {
    ffi::gamepad_button_name(kind_ordinal(kind), button as u8)
}

/// "LT", "R2", "ZL", ... for an axis on a pad of `kind`.
pub fn axis_name(kind: DeviceKind, axis: Axis) -> String {
    ffi::gamepad_axis_name(kind_ordinal(kind), axis as u8)
}

/// The mapping a pad uses (SDL's `guid,name,a:b0,...` text).
pub fn mapping(id: u32) -> Result<String, Error> {
    let mut error = String::new();
    let text = ffi::gamepad_mapping(id, &mut error);
    if error.is_empty() { Ok(text) } else { Err(Error::new(error)) }
}

/// Gives a pad another mapping, which is how any layout works; an empty string goes back to the default.
pub fn set_mapping(id: u32, mapping: &str) -> Result<(), Error> {
    status(ffi::gamepad_set_mapping(id, mapping))
}

/// Adds a whole mapping database (`gamecontrollerdb.txt`) for pads connected now or later; returns how many mappings were new or changed.
pub fn add_mappings(database: &str) -> Result<u32, Error> {
    let mut added = 0u32;
    status(ffi::gamepad_add_mappings(database, &mut added))?;
    Ok(added)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn trigger_effects_are_felt_the_same_on_every_pad() {
        let weapon = TriggerEffect::Weapon { start: 0.4, end: 0.8, strength: 1.0 };
        assert!((weapon.sample(0.6, 0.0).resistance - 1.0).abs() < 1e-3);
        assert!(weapon.sample(0.9, 0.0).past_break);
        assert_eq!(TriggerEffect::Off.sample(1.0, 0.0).resistance, 0.0);
    }

    #[test]
    fn labels_follow_the_pad_family() {
        assert_eq!(button_label(DeviceKind::Ps5, Button::South), Label::Cross);
        assert_eq!(button_label(DeviceKind::SwitchPro, Button::South), Label::B);
        assert_eq!(button_label(DeviceKind::XboxOne, Button::South), Label::A);
        assert_eq!(button_name(DeviceKind::Ps5, Button::LeftShoulder), "L1");
    }

    #[test]
    fn missing_pads_have_no_features() {
        assert!(capabilities(0xFFFF_FFF0).is_none());
        assert!(set_trigger_effect(0xFFFF_FFF0, TriggerSide::Left, TriggerEffect::Off).is_err());
        assert!(set_lightbar(0xFFFF_FFF0, 1, 2, 3).is_err());
        assert!(touchpad(0xFFFF_FFF0, 0).is_empty());
    }

    #[test]
    fn state_reads_buttons_and_axes() {
        let state = GamepadState { buttons: 1 << Button::South as u32 | 1 << Button::DpadLeft as u32, axes: [0.5, -0.5, 0.0, 0.0, 1.0, 0.0] };
        assert!(state.down(Button::South));
        assert!(state.down(Button::DpadLeft));
        assert!(!state.down(Button::East));
        assert_eq!(state.axis(Axis::LeftTrigger), 1.0);
        assert_eq!(state.axis(Axis::LeftY), -0.5);
    }

    #[test]
    fn unknown_devices_are_reported_as_such() {
        // No device has this id, with or without hardware attached.
        assert!(state(0xFFFF_FFF0).is_none());
        assert!(raw_state(0xFFFF_FFF0).is_none());
        assert!(rumble(0xFFFF_FFF0, 1.0, 1.0, 10).is_err());
    }
}
