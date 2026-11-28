#pragma once

#include <Foundation/Types.hpp>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace SFT::Foundation {

    /// What a `Watchdog` found.
    struct StallReport {
        /// The last stage the watched loop reported (`Watchdog::beat`); null if it never reported one.
        const char *stage = nullptr;
        /// How long it has been since the last beat.
        f64 seconds = 0.0;
        /// How many stalls have been reported so far, this one included.
        u64 count = 0;
    };

    /// Notices a loop that stopped making progress: a thread stuck inside the window system or a GPU driver call (a resize or move drag
    /// on Windows does this) does not log an error, it just never comes back, and nothing else in the process knows. The watched loop
    /// calls `beat("what it is about to do")` as it goes; a watchdog thread reports (once per stall) when no beat has come for
    /// `stall_seconds`, naming the last stage, and reports again when beats resume. It can also end the process after a longer stall
    /// (`abort_after_seconds`) so a supervisor can restart it, which is off by default.
    ///
    /// Beats are two relaxed atomic stores: cheap enough to call many times a frame. A loop that waits on purpose (an idle wait with no
    /// timeout) must `suspend()` around it, or wake up at least once per `stall_seconds`.
#if defined(__EMSCRIPTEN__)
    // The browser's single thread cannot be watched from another one, and it hangs the page rather than the process: a stand-in that does nothing.
    class Watchdog {
      public:
        struct Config {
            f64 stall_seconds = 10.0;
            f64 poll_seconds = 0.25;
            f64 abort_after_seconds = 0.0;
            std::string name = "main loop";
            std::function<void(const StallReport &)> on_stall;
            std::function<void(f64 seconds)> on_recover;
            std::function<void(const StallReport &)> on_abort;
            bool log = true;
        };
        explicit Watchdog(Config) {}
        void beat(const char *) noexcept {}
        void suspend(bool) noexcept {}
        [[nodiscard]] u64 stalls() const noexcept { return 0; }
        [[nodiscard]] bool stalled() const noexcept { return false; }
    };
#else
    class Watchdog {
      public:
        struct Config {
            /// Seconds without a beat that count as a stall.
            f64 stall_seconds = 10.0;
            /// How often the watchdog thread looks.
            f64 poll_seconds = 0.25;
            /// Ends the process (`std::abort`) after a stall this long; 0 never. Runs `on_abort` first when set.
            f64 abort_after_seconds = 0.0;
            /// Name used in log messages.
            std::string name = "main loop";
            /// Called on the watchdog thread when a stall is first noticed, in addition to the log message.
            std::function<void(const StallReport &)> on_stall;
            /// Called on the watchdog thread when beats resume after a reported stall, with how long it lasted.
            std::function<void(f64 seconds)> on_recover;
            /// Called on the watchdog thread just before an abort.
            std::function<void(const StallReport &)> on_abort;
            /// Log a warning on a stall. Off lets a caller that handles `on_stall` stay quiet.
            bool log = true;
        };

        explicit Watchdog(Config config);
        ~Watchdog();
        Watchdog(const Watchdog &) = delete;
        Watchdog &operator=(const Watchdog &) = delete;

        /// The watched loop is alive and about to do `stage`. `stage` must outlive the watchdog (a string literal).
        void beat(const char *stage) noexcept {
            stage_.store(stage, std::memory_order_relaxed);
            last_beat_ns_.store(now_ns(), std::memory_order_release);
        }

        /// While suspended nothing counts as a stall (a deliberate long wait). Resuming counts as a beat.
        void suspend(bool suspended) noexcept {
            suspended_.store(suspended, std::memory_order_relaxed);
            if (!suspended) {
                beat(stage_.load(std::memory_order_relaxed));
            }
        }

        /// Stalls reported so far.
        [[nodiscard]] u64 stalls() const noexcept { return stalls_.load(std::memory_order_relaxed); }
        /// Whether a reported stall is still going on.
        [[nodiscard]] bool stalled() const noexcept { return stalled_.load(std::memory_order_relaxed); }

        /// Monotonic nanoseconds, the clock beats are written with.
        [[nodiscard]] static i64 now_ns() noexcept;

      private:
        void run(std::stop_token stop);

        Config config_;
        std::atomic<i64> last_beat_ns_{0};
        std::atomic<const char *> stage_{nullptr};
        std::atomic<bool> suspended_{false};
        std::atomic<bool> stalled_{false};
        std::atomic<u64> stalls_{0};
        std::mutex wake_mutex_;
        std::condition_variable_any wake_;
        std::jthread thread_;
    };
#endif

} // namespace SFT::Foundation
