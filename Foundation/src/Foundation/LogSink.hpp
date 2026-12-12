#pragma once

/// Lets a caller — same-language C++ or a foreign FFI consumer — receive every log message the
/// engine produces, alongside whatever console/file sinks are already configured. This is what a
/// host application uses to build its own log viewer/console rather than only ever seeing what
/// this process's stdout shows.

#include <Foundation/Types.hpp>

#include <chrono>
#include <functional>
#include <string_view>

namespace SFT::Foundation {

    /// Where a message was logged from. `file` is relative to the project, uses forward slashes on every platform, and is valid only for the duration of
    /// the call that delivers it (copy it to keep it). `known()` is false for a message whose origin nobody supplied. See `Foundation/Log.hpp`.
    struct LogLocation {
        std::string_view file;
        u32 line = 0;
        /// The enclosing function as the compiler (or the binding) spells it; may be empty.
        std::string_view function;

        /// Reports whether a file was recorded.
        ///
        /// @return Returns `true` when `file` is not empty.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr bool known() const noexcept { return !file.empty(); }
    };

    /// Severity of a log message, ordinal-matched to `spdlog::level::level_enum` and to the FFI's
    /// `SturdyLogLevel` so both sides can `static_cast` between them without a translation table.
    enum class LogLevel : u8 {
        Trace = 0,
        Debug = 1,
        Info = 2,
        Warn = 3,
        Error = 4,
        Critical = 5,
    };

    /// Handle to a registered log sink, returned by `add_log_sink`.
    struct LogSinkId {
        u64 value = 0;

        /// Reports whether this handle refers to a real, still-registered sink.
        ///
        /// @return Returns `true` when nonzero; otherwise `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr bool is_valid() const noexcept { return value != 0; }
    };

    /// A caller-supplied function invoked once per log message. `message` is the formatted text
    /// alone (no timestamp/level prefix — the callback receives `level` separately to format
    /// however it likes); it is only valid for the duration of the call.
    using LogSinkCallback = std::function<void(LogLevel level, std::string_view message)>;

    /// One log message with everything known about it. The strings it refers to are only valid for the duration of the call.
    struct LogRecord {
        LogLevel level = LogLevel::Info;
        /// The formatted text alone: no timestamp, level or location prefix.
        std::string_view message;
        /// Where the message was logged from: the C++ call site, or the origin a binding reported with `log_at`. Not `known()` when nobody said.
        LogLocation where;
        /// The thread that logged it (an opaque number, stable for the thread's life).
        u64 thread_id = 0;
        std::chrono::system_clock::time_point time;
    };

    /// A caller-supplied function invoked once per log message with the full record, including where it came from.
    using LogRecordCallback = std::function<void(const LogRecord &record)>;

    /// Registers `callback` to run for every subsequent log message, in addition to the engine's
    /// own sinks. Safe to call from any thread, at any point — including before any other engine
    /// subsystem has started, since logging itself has no other dependencies.
    ///
    /// @param callback Function to invoke per message. A null/empty `std::function` is rejected
    ///        by returning an invalid `LogSinkId`.
    ///
    /// @return A handle to unregister the sink later with `remove_log_sink`, or an invalid
    ///         (`is_valid() == false`) handle if `callback` was empty.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] LogSinkId add_log_sink(LogSinkCallback callback);

    /// Like `add_log_sink`, but the callback receives the whole `LogRecord`: the message, its level, the project-relative file and line it was logged
    /// from, the thread and the time. Use this for a console or log viewer that wants to show or link to where a message came from.
    ///
    /// @param callback Function to invoke per message. A null/empty `std::function` is rejected by returning an invalid `LogSinkId`.
    ///
    /// @return A handle to unregister the sink with `remove_log_sink`, or an invalid handle if `callback` was empty.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] LogSinkId add_log_record_sink(LogRecordCallback callback);

    /// Unregisters a sink added by `add_log_sink` or `add_log_record_sink`. An invalid handle, or one already removed, is a
    /// no-op.
    ///
    /// @param id Handle returned by `add_log_sink` / `add_log_record_sink`.
    ///
    /// @note This function does not throw exceptions.
    void remove_log_sink(LogSinkId id) noexcept;

    /// Sets the minimum severity the engine logs, for every sink at once. Takes effect immediately, from any thread
    /// (a settings screen's "verbose logging" switch needs no relaunch).
    void set_log_level(LogLevel level) noexcept;

    /// Turns the engine's own console (stdout) output on or off without touching the file log or registered sinks, for
    /// hosts that route engine messages into their own logger through `add_log_sink` and would otherwise print twice.
    void set_console_logging_enabled(bool enabled) noexcept;

} // namespace SFT::Foundation
