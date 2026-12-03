#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <array>
#include <optional>
#include <string>
#include <vector>
#pragma endregion

#include <WindowManager/Gamepad.hpp>
#include <WindowManager/WindowEvent.hpp>

// Windows GameInput, the system's own game input service, as a source of input devices next to SDL. It is how Windows sees Xbox pads (Xbox
// One / Series, Elite, the Adaptive Controller and everything that presents as one): impulse triggers, the Guide and Share buttons, gyro and
// accelerometer where the pad has them, input while the window is in the background. Through the same service it also has
//
//   - lighting (per group: sticks, d-pad, face buttons, the center light, key lighting)           GameInput API 4
//   - touch surfaces (touchscreens and touchpads, including a pad's own) and their contacts        GameInput API 4
//   - haptic motors (grips and triggers) played as audio waveforms to the pad's haptic endpoint     GameInput API 2 and newer
//   - battery, through XInput for the pads it can be matched to
//   - raw controllers: wheels, flight sticks, arcade sticks and anything else with axes and buttons
//   - keyboard and mouse hardware descriptions (key count, rollover, polling rate, buttons, wheels) and raw high-resolution readings
//
// The service is reached at run time (`gameinput.dll` is loaded by name), so a Windows machine without it, a build made without the header, and
// every other platform simply have no GameInput devices and everything else carries on. The header (`GameInput.h`, API versions 1 to 4 from the
// Microsoft.GameInput package or the GDK) is needed only at build time; see `STURDY_GAMEINPUT_INCLUDE_DIR` in WindowManager/CMakeLists.txt.
// Each feature above says which API version it needs; a build against an older header reports the feature as absent.
//
// The ids of GameInput devices are `kIdBase` and up, so they never collide with SDL's. `Gamepads::list()`, `state()`, `rumble()`, `sensor()`,
// `touchpad()` and the rest take them like any other id; where GameInput and SDL both see the same pad, the pad is listed once, as GameInput's.
namespace SFT::WindowManager::Gamepads::GameInputBackend {

    inline constexpr u32 kIdBase = 0x8000'0000u;

    [[nodiscard]] constexpr bool owns(u32 id) noexcept {
        return id >= kIdBase;
    }

    /// One connected GameInput gamepad.
    struct Device {
        u32 id = 0;
        std::string name;
        u16 vendor = 0;
        u16 product = 0;
        /// The Xbox family of the pad (`Xbox360`, `XboxOne`, ...), or `Standard`.
        DeviceKind kind = DeviceKind::Standard;
        bool rumble = false;
        bool trigger_rumble = false;
        bool accelerometer = false;
        bool gyroscope = false;
        /// The pad has a Guide / Xbox button and a Share button the service reports.
        bool guide_button = false;
        bool share_button = false;
        /// Which lighting groups the pad has (`LightingGroup` bits); 0 when it has no lights or the build predates API 4.
        u32 lighting_groups = 0;
        /// Touch surfaces on the pad (API 4).
        u32 touch_surfaces = 0;
        /// Haptic motors the pad can play waveforms on (API 2 and newer); 0 when it has none.
        u32 haptic_motors = 0;
        /// Which GameInput API version the build was made against (1 to 4).
        u32 api_version = 0;
    };

    /// A device connected or disconnected since the last `take_changes`.
    struct Change {
        u32 id = 0;
        bool connected = false;
        /// The device is a gamepad or a raw controller (as opposed to a keyboard, a mouse or a touch surface).
        bool pad = false;
    };

    /// Starts the service: loads it, asks for background input, and registers for devices. Cheap to call again. False when the build has no
    /// GameInput, the platform is not Windows, or the service is not installed; nothing else here does anything then.
    [[nodiscard]] bool start() noexcept;
    [[nodiscard]] bool available() noexcept;
    /// Which GameInput API version this build speaks (0 when it does not).
    [[nodiscard]] u32 api_version() noexcept;
    void stop() noexcept;

    // -- Gamepads --

    [[nodiscard]] std::vector<Device> devices() noexcept;
    [[nodiscard]] std::optional<Device> device(u32 id) noexcept;
    [[nodiscard]] std::optional<State> state(u32 id) noexcept;
    /// x, y, z of the pad's gyroscope (rad/s) or accelerometer (m/s^2) in the engine's gamepad axes.
    [[nodiscard]] std::optional<std::array<f32, 3>> sensor(u32 id, SensorKind kind) noexcept;
    /// Motor strengths 0..1 (a negative one leaves that motor as it is); they stop by themselves after `duration_ms`. False for an unknown pad
    /// or one with no motors.
    [[nodiscard]] bool rumble(u32 id, f32 low_frequency, f32 high_frequency, f32 left_trigger, f32 right_trigger, u32 duration_ms) noexcept;
    /// Connects and disconnects (of every kind of device) since the last call, and ends the rumbles whose time is up.
    [[nodiscard]] std::vector<Change> take_changes() noexcept;

    // -- Battery --

    struct Battery {
        /// 0..100 from the four levels XInput reports (empty, low, medium, full), so 0, 25, 60 or 100; -1 for a wired pad.
        i32 percent = -1;
        bool wired = false;
        bool charging = false;
    };
    /// The pad's battery, read through XInput: exact on API 4 (the service says which XInput slot a pad is), and on older APIs only when one
    /// GameInput pad and one XInput slot are connected, since the two cannot otherwise be matched. `nullopt` when it cannot be told.
    [[nodiscard]] std::optional<Battery> battery(u32 id) noexcept;

    // -- Lighting (API 4) --

    enum LightingGroup : u32 {
        LightLeftThumbstick = 0x01,
        LightRightThumbstick = 0x02,
        LightDPad = 0x04,
        LightFaceButtons = 0x08,
        LightCenter = 0x10,
        LightKeyboardKey = 0x20,
        LightLeftHeadset = 0x40,
        LightRightHeadset = 0x80,
        LightAll = 0xFFFFFFFFu,
    };
    /// Colors the lights in `groups` (any of `LightingGroup`) of a pad or keyboard.
    [[nodiscard]] bool set_lighting(u32 id, u32 groups, u8 red, u8 green, u8 blue) noexcept;
    /// Gives the lights back to the system's own pattern.
    [[nodiscard]] bool reset_lighting(u32 id) noexcept;

    // -- Touch (API 4) --

    struct TouchSurfaceInfo {
        u32 index = 0;
        TouchSurface surface = TouchSurface::Unknown;
        u32 max_contacts = 0;
        /// Touchpads: the pad's size in its own units.
        u32 width = 0;
        u32 height = 0;
    };
    struct TouchContact {
        u64 id = 0;
        /// 0..1 across the pad, (0, 0) at the top left (touchpads); 0 for a touchscreen.
        f32 x = 0.0f;
        f32 y = 0.0f;
        /// Touchscreens: the position on screen, in pixels.
        i32 screen_x = 0;
        i32 screen_y = 0;
    };
    /// A device that has touch surfaces (a touchscreen or a standalone touchpad; a pad's own touchpad is listed with the pad).
    struct TouchDevice {
        u32 id = 0;
        std::string name;
        u16 vendor = 0;
        u16 product = 0;
        std::vector<TouchSurfaceInfo> surfaces;
    };
    [[nodiscard]] std::vector<TouchDevice> touch_devices() noexcept;
    [[nodiscard]] std::vector<TouchSurfaceInfo> touch_surfaces(u32 id) noexcept;
    [[nodiscard]] std::vector<TouchContact> touch_contacts(u32 id, u32 surface) noexcept;

    // -- Haptics (API 2 and newer) --

    /// Where a haptic motor sits in the pad.
    enum class HapticLocation : u8 { Unknown, LeftGrip, RightGrip, LeftTrigger, RightTrigger };
    /// The motors the pad can play waveforms on.
    [[nodiscard]] std::vector<HapticLocation> haptic_locations(u32 id) noexcept;
    /// Plays a sine of `frequency_hz` at `amplitude` (0..1) on the motor for `duration_ms`, with a short fade at each end so it does not click.
    /// The waveform goes to the pad's haptic audio endpoint through WASAPI. False when the pad has no such motor.
    [[nodiscard]] bool play_haptic(u32 id, HapticLocation location, f32 amplitude, f32 frequency_hz, u32 duration_ms) noexcept;
    void stop_haptics(u32 id) noexcept;

    // -- Raw controllers: wheels, flight sticks, arcade sticks, anything with axes and buttons --

    enum class ControllerClass : u8 { Other, Wheel, FlightStick, ArcadeStick };
    struct Controller {
        u32 id = 0;
        std::string name;
        u16 vendor = 0;
        u16 product = 0;
        ControllerClass controller_class = ControllerClass::Other;
        /// The controller has force-feedback or rumble motors (`Gamepads::rumble` drives them).
        bool rumble = false;
        u32 axes = 0;
        u32 buttons = 0;
        u32 hats = 0;
    };
    [[nodiscard]] std::vector<Controller> controllers() noexcept;
    /// Axes -1..1 (the service reports 0..1), buttons, and hats as bit sets (1 up, 2 right, 4 down, 8 left).
    [[nodiscard]] std::optional<RawState> controller_state(u32 id) noexcept;

    // -- Keyboards and mice --

    struct KeyboardInfo {
        u32 id = 0;
        std::string name;
        u16 vendor = 0;
        u16 product = 0;
        u32 key_count = 0;
        u32 function_key_count = 0;
        /// How many keys can be held and still be told apart (rollover).
        u32 max_simultaneous_keys = 0;
        /// 0 ANSI, 1 ISO, 2 Korean, 3 ABNT, 4 JIS, -1 unknown.
        i32 layout_kind = -1;
    };
    struct MouseInfo {
        u32 id = 0;
        std::string name;
        u16 vendor = 0;
        u16 product = 0;
        /// Buttons the mouse reports: left, right, middle and the two side buttons (up to 5), plus wheel tilt.
        u32 button_count = 0;
        /// How often the mouse reports, in Hz; 0 when unknown.
        u32 sample_rate_hz = 0;
        bool has_wheel_x = false;
        bool has_wheel_y = false;
    };
    [[nodiscard]] std::vector<KeyboardInfo> keyboards() noexcept;
    [[nodiscard]] std::vector<MouseInfo> mice() noexcept;

    /// A key held down on a GameInput keyboard.
    struct KeyDown {
        u32 scan_code = 0;
        /// The character the key makes now (0 for a key that makes none).
        u32 code_point = 0;
        u8 virtual_key = 0;
        bool dead_key = false;
    };
    [[nodiscard]] std::vector<KeyDown> keyboard_keys(u32 id) noexcept;

    /// What a GameInput mouse did since the last call: raw, unaccelerated motion counts and the buttons held now.
    struct MouseSample {
        /// Bit n is mouse button n + 1 (left, right, middle, side 1, side 2); bits 5 and 6 are wheel tilt left and right.
        u32 buttons = 0;
        i64 delta_x = 0;
        i64 delta_y = 0;
        i64 wheel_x = 0;
        i64 wheel_y = 0;
    };
    [[nodiscard]] std::optional<MouseSample> mouse_sample(u32 id) noexcept;

} // namespace SFT::WindowManager::Gamepads::GameInputBackend
