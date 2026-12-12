#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include <CxxApi/Types/Log.hpp>

namespace SFT::CxxApi {

    /// Receives every message the engine logs, so a game can host its own console or log viewer. The binding implements this
    /// once, forwarding to its own closure.
    class LogSinkCallback {
      public:
        virtual ~LogSinkCallback() = default;

        /// `message` is `length` bytes of UTF-8, not null-terminated, valid only for this call.
        ///
        /// Called from whichever thread produced the message, concurrently with other invocations: it must be thread-safe, must
        /// not block, and must not call back into the engine. Must not unwind.
        virtual void on_message(LogLevel level, const char *message, std::size_t length) noexcept = 0;
    };

    /// Like `LogSinkCallback`, but also told where the message was logged from, so a console or log viewer can show or link to it.
    class LogRecordCallback {
      public:
        virtual ~LogRecordCallback() = default;

        /// `message`, `file` and `function` are UTF-8 of the given byte lengths, not null-terminated, valid only for this call.
        /// `file` is relative to the project with forward slashes (empty when nobody reported an origin, then `line` is 0);
        /// `function` may be empty. `thread_id` is an opaque number, stable for the thread's life.
        ///
        /// Same threading rules as `LogSinkCallback::on_message`. Must not unwind.
        virtual void on_record(LogLevel level, const char *message, std::size_t message_length, const char *file, std::size_t file_length,
                               std::uint32_t line, const char *function, std::size_t function_length, std::uint64_t thread_id) noexcept = 0;
    };

    /// Registers a sink that receives each message together with its origin, and returns its handle (unregister it with
    /// `log_remove_sink`). Same lifetime and threading rules as `log_add_sink`.
    [[nodiscard]] std::uint64_t log_add_record_sink(std::unique_ptr<LogRecordCallback> callback);

    /// Registers a sink alongside the engine's own console and file sinks and returns its handle. Safe to call before the runtime
    /// starts, from any thread. The engine keeps `callback` alive until the sink is removed and no call is still running.
    [[nodiscard]] std::uint64_t log_add_sink(std::unique_ptr<LogSinkCallback> callback);
    /// Unregisters a sink. An unknown or already removed handle is not an error.
    void log_remove_sink(std::uint64_t sink) noexcept;

} // namespace SFT::CxxApi
