#pragma once

#include <Foundation/Foundation.hpp>

#include <SDL3/SDL.h>

#include <expected>
#include <mutex>

#include <WindowManager/WindowError.hpp>

// What the gamepad feature files share with Gamepad.cpp. Not public: it exposes SDL types.
namespace SFT::WindowManager::Gamepads::Detail {

    /// Guards the device tables. Hold it across `pad_locked` and every use of the pad it returns.
    [[nodiscard]] std::mutex &gamepad_mutex() noexcept;

    /// The open SDL gamepad for `id` after refreshing the device list. The caller holds `gamepad_mutex()`.
    [[nodiscard]] std::expected<SDL_Gamepad *, WindowError> pad_locked(u32 id) noexcept;

    /// A `WindowError` carrying SDL's last error text, or `fallback` when it has none.
    [[nodiscard]] WindowError sdl_failure(WindowErrorCode code, const char *fallback) noexcept;

} // namespace SFT::WindowManager::Gamepads::Detail
