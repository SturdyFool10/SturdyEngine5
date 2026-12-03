#include <WindowManager/InputDevices.hpp>

#include <WindowManager/GameInputBackend.hpp>

#include <SDL3/SDL.h>

namespace SFT::WindowManager::InputDevices {

    namespace {

        /// SDL lists keyboards, mice and touch devices only once its video subsystem is up, and bringing that up here would open a display
        /// connection nobody asked for (and one the GLFW provider does not want). So: ask only when a window provider already did.
        [[nodiscard]] bool ready() noexcept {
            return (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0;
        }

        [[nodiscard]] TouchSurface surface_of(SDL_TouchDeviceType type) noexcept {
            switch (type) {
                case SDL_TOUCH_DEVICE_DIRECT: return TouchSurface::Touchscreen;
                case SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE: return TouchSurface::TrackpadAbsolute;
                case SDL_TOUCH_DEVICE_INDIRECT_RELATIVE: return TouchSurface::TrackpadRelative;
                default: return TouchSurface::Unknown;
            }
        }

    } // namespace

    namespace {

        // GameInput describes its devices without needing a window, so they are listed whether or not SDL's video is up.
        [[nodiscard]] std::vector<Keyboard> game_input_keyboards() noexcept {
            std::vector<Keyboard> out;
            try {
                (void)Gamepads::GameInputBackend::start();
                for (const auto &k : Gamepads::GameInputBackend::keyboards()) {
                    out.push_back(Keyboard{k.id, k.name, Source::GameInput, k.key_count, k.function_key_count, k.max_simultaneous_keys, k.layout_kind, k.vendor, k.product});
                }
            } catch (...) {
                out.clear();
            }
            return out;
        }

        [[nodiscard]] std::vector<Mouse> game_input_mice() noexcept {
            std::vector<Mouse> out;
            try {
                (void)Gamepads::GameInputBackend::start();
                for (const auto &m : Gamepads::GameInputBackend::mice()) {
                    out.push_back(Mouse{m.id, m.name, Source::GameInput, m.button_count, m.sample_rate_hz, m.has_wheel_x, m.has_wheel_y, m.vendor, m.product});
                }
            } catch (...) {
                out.clear();
            }
            return out;
        }

        [[nodiscard]] std::vector<TouchDevice> game_input_touch() noexcept {
            std::vector<TouchDevice> out;
            try {
                (void)Gamepads::GameInputBackend::start();
                for (const auto &device : Gamepads::GameInputBackend::touch_devices()) {
                    for (const auto &surface : device.surfaces) {
                        TouchDevice entry;
                        entry.id = device.id;
                        entry.name = device.name;
                        entry.surface = surface.surface;
                        entry.fingers = static_cast<u32>(Gamepads::GameInputBackend::touch_contacts(device.id, surface.index).size());
                        entry.source = Source::GameInput;
                        entry.max_contacts = surface.max_contacts;
                        entry.width = surface.width;
                        entry.height = surface.height;
                        entry.surface_index = surface.index;
                        out.push_back(std::move(entry));
                    }
                }
            } catch (...) {
                out.clear();
            }
            return out;
        }

    } // namespace

    std::vector<Keyboard> keyboards() noexcept {
        std::vector<Keyboard> out = game_input_keyboards();
        if (!ready()) {
            return out;
        }
        try {
            int count = 0;
            if (SDL_KeyboardID *ids = SDL_GetKeyboards(&count)) {
                for (int i = 0; i < count; ++i) {
                    const char *name = SDL_GetKeyboardNameForID(ids[i]);
                    out.push_back(Keyboard{static_cast<u32>(ids[i]), name != nullptr ? name : ""});
                }
                SDL_free(ids);
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::vector<Mouse> mice() noexcept {
        std::vector<Mouse> out = game_input_mice();
        if (!ready()) {
            return out;
        }
        try {
            int count = 0;
            if (SDL_MouseID *ids = SDL_GetMice(&count)) {
                for (int i = 0; i < count; ++i) {
                    const char *name = SDL_GetMouseNameForID(ids[i]);
                    out.push_back(Mouse{static_cast<u32>(ids[i]), name != nullptr ? name : ""});
                }
                SDL_free(ids);
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::vector<TouchDevice> touch_devices() noexcept {
        std::vector<TouchDevice> out = game_input_touch();
        if (!ready()) {
            return out;
        }
        try {
            int count = 0;
            if (SDL_TouchID *ids = SDL_GetTouchDevices(&count)) {
                for (int i = 0; i < count; ++i) {
                    TouchDevice device;
                    device.id = static_cast<u64>(ids[i]);
                    if (const char *name = SDL_GetTouchDeviceName(ids[i])) {
                        device.name = name;
                    }
                    device.surface = surface_of(SDL_GetTouchDeviceType(ids[i]));
                    int fingers = 0;
                    if (SDL_Finger **list = SDL_GetTouchFingers(ids[i], &fingers)) {
                        device.fingers = static_cast<u32>(fingers);
                        SDL_free(list);
                    }
                    out.push_back(std::move(device));
                }
                SDL_free(ids);
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    bool has_keyboard() noexcept {
        return (ready() && SDL_HasKeyboard()) || !game_input_keyboards().empty();
    }

    bool has_mouse() noexcept {
        return (ready() && SDL_HasMouse()) || !game_input_mice().empty();
    }

    // The modifier table in Keyboard.hpp spells out SDL's values; this is where it is held to them.
    // A side key sets its own bit and the generic one (Shift is set when either Shift is down).
    constexpr auto bits = [](KeyModifiers a, KeyModifiers b) { return static_cast<u32>(a) | static_cast<u32>(b); };
    static_assert(key_modifiers_from_sdl(SDL_KMOD_LSHIFT) == bits(KeyModifiers::Shift, KeyModifiers::ShiftLeft) &&
                  key_modifiers_from_sdl(SDL_KMOD_RSHIFT) == bits(KeyModifiers::Shift, KeyModifiers::ShiftRight) &&
                  key_modifiers_from_sdl(SDL_KMOD_SHIFT) == (bits(KeyModifiers::Shift, KeyModifiers::ShiftLeft) | static_cast<u32>(KeyModifiers::ShiftRight)));
    static_assert(key_modifiers_from_sdl(SDL_KMOD_LCTRL) == bits(KeyModifiers::Control, KeyModifiers::ControlLeft) &&
                  key_modifiers_from_sdl(SDL_KMOD_RCTRL) == bits(KeyModifiers::Control, KeyModifiers::ControlRight));
    static_assert(key_modifiers_from_sdl(SDL_KMOD_LALT) == bits(KeyModifiers::Alt, KeyModifiers::AltLeft) &&
                  key_modifiers_from_sdl(SDL_KMOD_RALT) == bits(KeyModifiers::Alt, KeyModifiers::AltRight));
    static_assert(key_modifiers_from_sdl(SDL_KMOD_LGUI) == bits(KeyModifiers::Super, KeyModifiers::SuperLeft) &&
                  key_modifiers_from_sdl(SDL_KMOD_RGUI) == bits(KeyModifiers::Super, KeyModifiers::SuperRight));
    static_assert(key_modifiers_from_sdl(SDL_KMOD_NUM) == static_cast<u32>(KeyModifiers::NumLock) &&
                  key_modifiers_from_sdl(SDL_KMOD_CAPS) == static_cast<u32>(KeyModifiers::CapsLock) &&
                  key_modifiers_from_sdl(SDL_KMOD_MODE) == static_cast<u32>(KeyModifiers::AltGr) &&
                  key_modifiers_from_sdl(SDL_KMOD_SCROLL) == static_cast<u32>(KeyModifiers::ScrollLock));

    std::optional<KeyModifiers> current_modifiers() noexcept {
        if (!ready()) {
            return std::nullopt;
        }
        return static_cast<KeyModifiers>(key_modifiers_from_sdl(static_cast<u32>(SDL_GetModState())));
    }

    std::optional<bool> caps_lock() noexcept {
        const auto mods = current_modifiers();
        return mods ? std::optional<bool>{(static_cast<u32>(*mods) & static_cast<u32>(KeyModifiers::CapsLock)) != 0} : std::nullopt;
    }

    std::optional<bool> num_lock() noexcept {
        const auto mods = current_modifiers();
        return mods ? std::optional<bool>{(static_cast<u32>(*mods) & static_cast<u32>(KeyModifiers::NumLock)) != 0} : std::nullopt;
    }

    std::optional<bool> scroll_lock() noexcept {
        const auto mods = current_modifiers();
        return mods ? std::optional<bool>{(static_cast<u32>(*mods) & static_cast<u32>(KeyModifiers::ScrollLock)) != 0} : std::nullopt;
    }

    std::vector<RawKey> raw_keyboard_keys(u32 id) noexcept {
        std::vector<RawKey> out;
        try {
            for (const auto &key : Gamepads::GameInputBackend::keyboard_keys(id)) {
                out.push_back(RawKey{key.scan_code, key.code_point, key.virtual_key, key.dead_key});
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::optional<RawMouseSample> raw_mouse_sample(u32 id) noexcept {
        if (const auto sample = Gamepads::GameInputBackend::mouse_sample(id)) {
            return RawMouseSample{sample->buttons, sample->delta_x, sample->delta_y, sample->wheel_x, sample->wheel_y};
        }
        return std::nullopt;
    }

    bool has_touchscreen() noexcept {
        for (const TouchDevice &device : touch_devices()) {
            if (device.surface == TouchSurface::Touchscreen) {
                return true;
            }
        }
        return false;
    }

    bool has_screen_keyboard() noexcept {
        return ready() && SDL_HasScreenKeyboardSupport();
    }

    Inventory query() noexcept {
        Inventory out;
        out.windowing_ready = ready();
        out.keyboards = keyboards();
        out.mice = mice();
        out.touch_devices = touch_devices();
        if (const auto pads = Gamepads::list()) {
            out.gamepads = *pads;
        }
        out.has_keyboard = (out.windowing_ready && SDL_HasKeyboard()) || !out.keyboards.empty();
        out.has_mouse = (out.windowing_ready && SDL_HasMouse()) || !out.mice.empty();
        for (const TouchDevice &device : out.touch_devices) {
            out.has_touchscreen = out.has_touchscreen || device.surface == TouchSurface::Touchscreen;
            out.has_trackpad = out.has_trackpad || device.surface == TouchSurface::TrackpadAbsolute || device.surface == TouchSurface::TrackpadRelative;
        }
        for (const Gamepads::Info &pad : out.gamepads) {
            out.has_gamepad = out.has_gamepad || pad.mapped;
            out.has_motion_gamepad = out.has_motion_gamepad || pad.has_gyroscope;
        }
        out.has_screen_keyboard = out.windowing_ready && SDL_HasScreenKeyboardSupport();

        // A desktop has a keyboard and a mouse by default; what decides the scheme is what is there beyond them.
        const bool desk = out.has_keyboard || out.has_mouse;
        const int kinds = (desk ? 1 : 0) + (out.has_touchscreen ? 1 : 0) + (out.has_gamepad ? 1 : 0);
        if (kinds == 0) {
            out.scheme = Scheme::None;
        } else if (kinds > 1) {
            out.scheme = Scheme::Mixed;
        } else if (desk) {
            out.scheme = Scheme::KeyboardMouse;
        } else if (out.has_touchscreen) {
            out.scheme = Scheme::Touch;
        } else {
            out.scheme = Scheme::Gamepad;
        }
        return out;
    }

    std::string key_name(i32 scancode) noexcept {
        try {
            const SDL_Keycode key = SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(scancode), SDL_KMOD_NONE, false);
            const char *name = SDL_GetKeyName(key);
            return name != nullptr ? std::string{name} : std::string{};
        } catch (...) {
            return {};
        }
    }

    std::string physical_key_name(i32 scancode) noexcept {
        try {
            const char *name = SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode));
            return name != nullptr ? std::string{name} : std::string{};
        } catch (...) {
            return {};
        }
    }

    std::string keycode_name(i32 key) noexcept {
        try {
            const char *name = SDL_GetKeyName(static_cast<SDL_Keycode>(key));
            return name != nullptr ? std::string{name} : std::string{};
        } catch (...) {
            return {};
        }
    }

    std::string_view scheme_name(Scheme scheme) noexcept {
        switch (scheme) {
            case Scheme::KeyboardMouse: return "keyboard_mouse";
            case Scheme::Touch: return "touch";
            case Scheme::Gamepad: return "gamepad";
            case Scheme::Mixed: return "mixed";
            default: return "none";
        }
    }

} // namespace SFT::WindowManager::InputDevices
