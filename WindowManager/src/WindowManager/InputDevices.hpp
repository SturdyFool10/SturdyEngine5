#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <optional>
#include <string>
#include <vector>
#pragma endregion

#include <WindowManager/Gamepad.hpp>
#include <WindowManager/GamepadFeatures.hpp>
#include <WindowManager/WindowEvent.hpp>

// Asking the machine what it has to play with, at run time: which keyboards, mice, touch surfaces and gamepads are plugged in right now, what
// kind of touch each is, whether there is an on-screen keyboard, and what a key is called on this keyboard layout. Everything is a question
// answered from the system's own list when asked; nothing is cached, so a device plugged in a moment ago is there.
namespace SFT::WindowManager::InputDevices {

    /// Which service describes a device. SDL's devices are the ones window events name (`WindowEventSource::device`); GameInput's are described
    /// in more detail (rollover, polling rate, buttons, wheels) and can be read raw (`raw_keyboard_keys`, `raw_mouse_sample`), but their ids are
    /// GameInput's own (0x80000000 and up), so the same physical keyboard can appear once from each.
    enum class Source : u8 { Sdl, GameInput };

    struct Keyboard {
        /// The id keyboard events carry in `WindowEventSource::device` (SDL's), or a GameInput id.
        u32 id = 0;
        std::string name;
        Source source = Source::Sdl;
        /// GameInput only (0 when the service does not say): keys, function keys, and how many can be held at once and still be told apart.
        u32 key_count = 0;
        u32 function_key_count = 0;
        u32 max_simultaneous_keys = 0;
        /// 0 ANSI, 1 ISO, 2 Korean, 3 ABNT, 4 JIS, -1 unknown.
        i32 layout_kind = -1;
        u16 vendor = 0;
        u16 product = 0;
    };

    struct Mouse {
        /// The id mouse events carry in `WindowEventSource::device` (SDL's), or a GameInput id.
        u32 id = 0;
        std::string name;
        Source source = Source::Sdl;
        /// GameInput only: buttons (up to 5), how often the mouse reports in Hz (0 when unknown), and which wheels it has.
        u32 button_count = 0;
        u32 sample_rate_hz = 0;
        bool has_wheel_x = false;
        bool has_wheel_y = false;
        u16 vendor = 0;
        u16 product = 0;
    };

    struct TouchDevice {
        u64 id = 0;
        std::string name;
        TouchSurface surface = TouchSurface::Unknown;
        /// Fingers on it right now.
        u32 fingers = 0;
        Source source = Source::Sdl;
        /// GameInput only: how many contacts the surface can track, and a touchpad's size in its own units.
        u32 max_contacts = 0;
        u32 width = 0;
        u32 height = 0;
        /// GameInput surfaces of one device are listed separately; this is the surface's index on its device.
        u32 surface_index = 0;
    };

    /// A key held down on a GameInput keyboard, raw: the scan code, the character it makes now (0 for none) and the virtual key.
    struct RawKey {
        u32 scan_code = 0;
        u32 code_point = 0;
        u8 virtual_key = 0;
        bool dead_key = false;
    };

    /// What a GameInput mouse did since the last call, raw and unaccelerated.
    struct RawMouseSample {
        /// Bit n is mouse button n + 1 (left, right, middle, side 1, side 2); bits 5 and 6 are wheel tilt left and right.
        u32 buttons = 0;
        i64 delta_x = 0;
        i64 delta_y = 0;
        i64 wheel_x = 0;
        i64 wheel_y = 0;
    };

    /// How the player is most likely to play on this machine, from what is plugged in. A hint to start from: `InputState::last_input` says what
    /// they are using this minute.
    enum class Scheme : u8 {
        /// Nothing that looks like an input device.
        None,
        KeyboardMouse,
        Touch,
        Gamepad,
        /// More than one of the above (a laptop with a touchscreen, a desktop with a pad).
        Mixed,
    };

    /// Everything the machine says it has.
    struct Inventory {
        std::vector<Keyboard> keyboards;
        std::vector<Mouse> mice;
        std::vector<TouchDevice> touch_devices;
        std::vector<Gamepads::Info> gamepads;

        bool has_keyboard = false;
        bool has_mouse = false;
        /// A touchscreen (direct touch), as opposed to a trackpad.
        bool has_touchscreen = false;
        /// A trackpad that reports fingers.
        bool has_trackpad = false;
        bool has_gamepad = false;
        /// A pad with a gyroscope.
        bool has_motion_gamepad = false;
        /// The system can show an on-screen keyboard (a tablet, a phone, a deck in desktop mode).
        bool has_screen_keyboard = false;
        /// False when the windowing system is not running yet, so keyboards, mice and touch could not be listed (gamepads still are).
        bool windowing_ready = false;
        Scheme scheme = Scheme::None;
    };

    /// The current inventory. Never fails: what cannot be asked is left empty and `windowing_ready` says so.
    [[nodiscard]] Inventory query() noexcept;

    /// The keyboards, mice and touch devices alone (cheaper than `query`).
    [[nodiscard]] std::vector<Keyboard> keyboards() noexcept;
    [[nodiscard]] std::vector<Mouse> mice() noexcept;
    [[nodiscard]] std::vector<TouchDevice> touch_devices() noexcept;

    [[nodiscard]] bool has_keyboard() noexcept;
    [[nodiscard]] bool has_mouse() noexcept;
    [[nodiscard]] bool has_touchscreen() noexcept;
    [[nodiscard]] bool has_screen_keyboard() noexcept;

    /// What the key at a physical position is called on the player's keyboard layout ("Q" on QWERTY, "A" on AZERTY at the same place), for
    /// prompts like "Press W to move". `scancode` is `WindowKeyboardEvent::scancode`. Empty for a key with no name.
    [[nodiscard]] std::string key_name(i32 scancode) noexcept;
    /// The key's physical name, the same on every layout ("Q" for the key at QWERTY's Q).
    [[nodiscard]] std::string physical_key_name(i32 scancode) noexcept;
    /// The name of a key by the character it makes (`WindowKeyboardEvent::key`).
    [[nodiscard]] std::string keycode_name(i32 key) noexcept;

    /// The keyboard's modifier state right now, straight from the window system: Shift, Control, Alt and Super held (and which side), AltGr,
    /// and Caps Lock, Num Lock and Scroll Lock *on or off*. `nullopt` until a window provider has started SDL's video (the GLFW provider cannot
    /// be asked; its key events still carry the Caps Lock and Num Lock state).
    [[nodiscard]] std::optional<KeyModifiers> current_modifiers() noexcept;
    /// Whether Caps Lock / Num Lock / Scroll Lock is on; `nullopt` when the window system cannot be asked.
    [[nodiscard]] std::optional<bool> caps_lock() noexcept;
    [[nodiscard]] std::optional<bool> num_lock() noexcept;
    [[nodiscard]] std::optional<bool> scroll_lock() noexcept;

    /// The keys held on a GameInput keyboard (empty for any other id). Reads the hardware directly, so it sees keys while the window is in the
    /// background and sees every key of a gaming keyboard's rollover.
    [[nodiscard]] std::vector<RawKey> raw_keyboard_keys(u32 id) noexcept;
    /// The raw motion of a GameInput mouse since the last call (`nullopt` for any other id): counts straight from the sensor, with no pointer
    /// acceleration, at the mouse's own polling rate.
    [[nodiscard]] std::optional<RawMouseSample> raw_mouse_sample(u32 id) noexcept;

    [[nodiscard]] std::string_view scheme_name(Scheme scheme) noexcept;

} // namespace SFT::WindowManager::InputDevices
