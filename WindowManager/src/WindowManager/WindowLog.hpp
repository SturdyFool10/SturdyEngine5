#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <spdlog/spdlog.h>

#include <utility>
#pragma endregion

namespace SFT::WindowManager::Detail {

    /// Performs the window log operation for `Detail` using the supplied arguments.
    ///
    /// @param level `level` value used by the operation.
    /// @param format Format used for the resource, render target, or conversion.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void window_log(spdlog::level::level_enum level, Foundation::LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        Foundation::log(level, format, std::forward<Args>(args)...);
    }

    /// Performs the window trace operation for `Detail` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void window_trace(Foundation::LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        window_log(spdlog::level::trace, format, std::forward<Args>(args)...);
    }

    /// Performs the window debug operation for `Detail` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void window_debug(Foundation::LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        window_log(spdlog::level::trace, format, std::forward<Args>(args)...);
    }

    /// Performs the window info operation for `Detail` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void window_info(Foundation::LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        window_log(spdlog::level::trace, format, std::forward<Args>(args)...);
    }

    /// Performs the window warn operation for `Detail` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void window_warn(Foundation::LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        window_log(spdlog::level::warn, format, std::forward<Args>(args)...);
    }

    /// Performs the window error operation for `Detail` using the supplied arguments.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void window_error(Foundation::LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        window_log(spdlog::level::err, format, std::forward<Args>(args)...);
    }

} // namespace SFT::WindowManager::Detail
