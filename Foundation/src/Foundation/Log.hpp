#pragma once

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/spdlog.h>

#include <Foundation/ConsoleDiagnostic.hpp>
#include <Foundation/LogSink.hpp>
#include <Foundation/Types.hpp>

#include <concepts>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

using std::string_view;

/// Every log call records where it was made.
///
/// A call such as `log_error("lost {} frames", n)` captures its own call site (`std::source_location`) through the format-string parameter, so no call
/// site changes and none can forget it. The record that reaches a sink carries the file **relative to the project** with forward slashes on every platform
/// (`Renderer/src/Renderer/Foo.cpp`, never `C:\work\SturdyEngine5\Renderer\...`) and the line. The console and the log file print it as `[file:line]`
/// between the level and the message; sinks registered with `add_log_record_sink` (and, through the C ABI, `sturdy_log_add_record_sink`) receive it as
/// data. Code that is not C++ reports its own location with `log_at` (`sturdy_log_message_at`).
///
/// "Relative to the project": the engine's own checkout is always a root. An application adds its own source directory with `add_log_project_root` so its
/// files read `Game/src/Player.cpp` as well; the longest matching root wins, and a file under no root keeps its normalised path.

namespace SFT::Foundation {

    /// Registers `path` as a project root: files below it are logged relative to it. The engine's own checkout is already one. Safe to call from any
    /// thread at any time; sites that already logged are re-resolved.
    ///
    /// @param path A directory, with either kind of slash. Relative paths and empty text are ignored.
    ///
    /// @note This function does not throw exceptions.
    void add_log_project_root(string_view path) noexcept;

    /// Resolves `file` (as a compiler spells it) the way the log does: backslashes become `/`, `.` and `..` segments are folded, and the longest registered
    /// project root is removed from the front. Comparison is case-insensitive on Windows.
    ///
    /// @param file Absolute or relative path.
    ///
    /// @return The project-relative path, or the normalised path when no root matches.
    /// @note This function does not throw exceptions.
    [[nodiscard]] std::string log_relative_path(string_view file) noexcept;

    /// The pure form of `log_relative_path`, for tools and tests: explicit roots and case rule, no global state.
    ///
    /// @param file Absolute or relative path, with either kind of slash.
    /// @param roots Directories to strip, in any form (a trailing slash is optional).
    /// @param case_insensitive Compare roots without regard to case (Windows paths).
    ///
    /// @return The normalised path with the longest matching root removed.
    /// @note This function does not throw exceptions.
    [[nodiscard]] std::string make_relative_log_path(string_view file, std::span<const std::string> roots, bool case_insensitive) noexcept;

    /// Turns the `[file:line]` text in the console and log-file output on or off (default on). Sinks that receive records are not affected: they always get
    /// the location as data.
    ///
    /// @param enabled Whether to print the location.
    ///
    /// @note This function does not throw exceptions.
    void set_log_location_in_output(bool enabled) noexcept;

    /// Logs `message` with an explicit origin, for code that is not a C++ call site (a binding, a plugin, a script). An unknown `where` logs without one.
    ///
    /// @param level Severity.
    /// @param message Text, logged as is.
    /// @param where Origin; the file is resolved like any other (so an absolute path becomes project-relative).
    ///
    /// @note This function does not throw exceptions.
    void log_at(spdlog::level::level_enum level, string_view message, const LogLocation &where) noexcept;

    namespace detail {
        /// Whether a message at `level` would reach any sink (checked before any path work is done).
        ///
        /// @param level Severity.
        ///
        /// @return Returns `true` when the default logger admits `level`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool log_enabled(spdlog::level::level_enum level) noexcept;

        /// The call site as the logger wants it: a project-relative, forward-slash path with a lifetime of the whole process (resolved once per file and
        /// cached per thread), the line and the function name.
        ///
        /// @param where The call site.
        ///
        /// @return Returns the spdlog source location to log with.
        /// @note This function does not throw exceptions.
        [[nodiscard]] spdlog::source_loc to_source_loc(const std::source_location &where) noexcept;

        /// Logs an already formatted message.
        ///
        /// @param level Severity.
        /// @param where The call site.
        /// @param message Text.
        ///
        /// @note This function does not throw exceptions.
        void emit(spdlog::level::level_enum level, const std::source_location &where, string_view message) noexcept;
    } // namespace detail

    /// A format string that remembers where it was written. Calls pass a string literal exactly as before (it is checked at compile time against the
    /// arguments); the default argument supplies the call site. It is never named at a call site.
    ///
    /// @tparam Args The format arguments' types.
    template <typename... Args>
    struct LogFormat {
        spdlog::format_string_t<Args...> format;
        std::source_location where;

        /// Accepts a literal (or any constant string) and captures the call site.
        ///
        /// @param text The format string; must be a constant expression.
        /// @param location Defaults to the caller's own location.
        template <typename S>
            requires std::convertible_to<const S &, std::string_view>
        consteval LogFormat(const S &text, std::source_location location = std::source_location::current()) : format(text), where(location) {}

        /// Accepts `fmt::runtime(text)` for a format string only known at run time.
        ///
        /// @param text The runtime format string.
        /// @param location Defaults to the caller's own location.
        LogFormat(decltype(::fmt::runtime(std::string_view{})) text, std::source_location location = std::source_location::current()) : format(text), where(location) {}
    };

    /// Logs the supplied or associated value/state using the supplied arguments and current state.
    ///
    /// @param level `level` value used by the operation.
    /// @param format The format string (a literal, checked against `args` at compile time) and, implicitly, the call site.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void log(spdlog::level::level_enum level, LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        try {
            if (!detail::log_enabled(level)) {
                return;
            }
            ::spdlog::log(detail::to_source_loc(format.where), level, format.format, std::forward<Args>(args)...);
        } catch (...) {
        }
    }


    /// Logs the supplied or associated value/state using the supplied arguments and current state.
    ///
    /// @param level `level` value used by the operation.
    /// @param message Text consumed by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log(spdlog::level::level_enum level, string_view message, std::source_location where = std::source_location::current()) noexcept;


    /// Logs trace using the supplied arguments and current state.
    ///
    /// @param format The format string and, implicitly, the call site.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void log_trace(LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        log(spdlog::level::trace, format, std::forward<Args>(args)...);
    }

    /// Logs trace using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log_trace(string_view message, std::source_location where = std::source_location::current()) noexcept;


    /// Logs a debug-level message. The engine keeps one severity for everything that is not a problem report: it is emitted at
    /// `trace`, the lowest, so an application chooses whether to see it by setting the log level (`set_log_level`), and a
    /// registered sink receives it only when that level admits it. Only `log_warn` and `log_error` report problems.
    ///
    /// @param format The format string and, implicitly, the call site.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void log_debug(LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        log(spdlog::level::trace, format, std::forward<Args>(args)...);
    }

    /// Logs a debug-level message at `trace` severity (see the formatted overload).
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log_debug(string_view message, std::source_location where = std::source_location::current()) noexcept;


    /// Logs an informational message. Like `log_debug` it is emitted at `trace`, the lowest severity: progress, timing and status
    /// lines are not problems and must not compete with warnings and errors for an application's attention by default.
    ///
    /// @param format The format string and, implicitly, the call site.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void log_info(LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        log(spdlog::level::trace, format, std::forward<Args>(args)...);
    }

    /// Logs an informational message at `trace` severity (see the formatted overload).
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log_info(string_view message, std::source_location where = std::source_location::current()) noexcept;


    /// Logs warn using the supplied arguments and current state.
    ///
    /// @param format The format string and, implicitly, the call site.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void log_warn(LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        log(spdlog::level::warn, format, std::forward<Args>(args)...);
    }

    /// Logs warn using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log_warn(string_view message, std::source_location where = std::source_location::current()) noexcept;


    /// Logs error using the supplied arguments and current state.
    ///
    /// @param format The format string and, implicitly, the call site.
    /// @param args `args` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    template <typename... Args>
    void log_error(LogFormat<std::type_identity_t<Args>...> format, Args &&...args) noexcept {
        log(spdlog::level::err, format, std::forward<Args>(args)...);
    }

    /// Logs error using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log_error(string_view message, std::source_location where = std::source_location::current()) noexcept;


    /// Logs diagnostic using the supplied arguments and current state.
    ///
    /// @param diagnostic `diagnostic` value used by the operation.
    /// @param where The call site (captured automatically).
    ///
    /// @note This function does not throw exceptions.
    void log_diagnostic(const ConsoleDiagnostic &diagnostic, std::source_location where = std::source_location::current()) noexcept;


    /// Flushes logs.
    ///
    /// @note This function does not throw exceptions.
    void flush_logs() noexcept;


    /// Initializes file logging for use.
    ///
    /// @param log_file_path Filesystem path identifying the target resource.
    /// @param max_file_size_bytes Size of the relevant data in bytes.
    /// @param max_rotated_files `max_rotated_files` value used by the operation.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function does not throw exceptions.
    bool init_file_logging(
        const std::filesystem::path &log_file_path,
        std::size_t max_file_size_bytes = 5 * 1024 * 1024,
        std::size_t max_rotated_files = 3) noexcept;

} // namespace SFT::Foundation
