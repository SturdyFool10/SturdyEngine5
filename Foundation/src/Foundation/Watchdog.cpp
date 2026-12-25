// @pre
#include <Foundation/RamUsage.hpp>
#include <Foundation/Watchdog.hpp>

#if !defined(__EMSCRIPTEN__)

#include <Foundation/Log.hpp>

#include <chrono>
#include <cstdlib>
#include <utility>
// @code

namespace SFT::Foundation {

    i64 Watchdog::now_ns() noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    Watchdog::Watchdog(Config config) : config_(std::move(config)) {
        last_beat_ns_.store(now_ns(), std::memory_order_relaxed);
        thread_ = std::jthread([this](std::stop_token stop) {
            Memory::track_current_thread_stack("Watchdog");
            run(stop);
        });
    }

    Watchdog::~Watchdog() {
        thread_.request_stop();
        wake_.notify_all();
        // The jthread joins as it is destroyed.
    }

    void Watchdog::run(std::stop_token stop) {
        const auto poll = std::chrono::duration<f64>(config_.poll_seconds > 0.0 ? config_.poll_seconds : 0.25);
        i64 reported_at_beat = 0; // the beat a reported stall was reported against
        f64 reported_seconds = 0.0;
        while (!stop.stop_requested()) {
            {
                std::unique_lock lock(wake_mutex_);
                wake_.wait_for(lock, stop, std::chrono::duration_cast<std::chrono::milliseconds>(poll), [] { return false; });
            }
            if (stop.stop_requested()) {
                break;
            }
            const i64 beat = last_beat_ns_.load(std::memory_order_acquire);
            const f64 silent = static_cast<f64>(now_ns() - beat) * 1.0e-9;
            if (stalled_.load(std::memory_order_relaxed)) {
                if (beat != reported_at_beat) {
                    // Beats are back.
                    stalled_.store(false, std::memory_order_relaxed);
                    if (config_.log) {
                        log_info("watchdog: the {} is making progress again after about {:.1f} s", config_.name, reported_seconds);
                    }
                    if (config_.on_recover) {
                        config_.on_recover(reported_seconds);
                    }
                    continue;
                }
                reported_seconds = silent;
                if (config_.abort_after_seconds > 0.0 && silent >= config_.abort_after_seconds && !suspended_.load(std::memory_order_relaxed)) {
                    const StallReport report{stage_.load(std::memory_order_relaxed), silent, stalls_.load(std::memory_order_relaxed)};
                    log_error("watchdog: the {} has not made progress for {:.1f} s (last stage: {}); ending the process", config_.name, silent,
                              report.stage != nullptr ? report.stage : "unknown");
                    if (config_.on_abort) {
                        config_.on_abort(report);
                    }
                    std::abort();
                }
                continue;
            }
            if (!suspended_.load(std::memory_order_relaxed) && silent >= config_.stall_seconds) {
                const u64 count = stalls_.fetch_add(1, std::memory_order_relaxed) + 1;
                stalled_.store(true, std::memory_order_relaxed);
                reported_at_beat = beat;
                reported_seconds = silent;
                const StallReport report{stage_.load(std::memory_order_relaxed), silent, count};
                if (config_.log) {
                    log_warn("watchdog: the {} has not made progress for {:.1f} s (last stage: {}); a call into the window system or the graphics "
                             "driver may be stuck",
                             config_.name, silent, report.stage != nullptr ? report.stage : "unknown");
                }
                if (config_.on_stall) {
                    config_.on_stall(report);
                }
            }
        }
    }

} // namespace SFT::Foundation

#endif // !__EMSCRIPTEN__
