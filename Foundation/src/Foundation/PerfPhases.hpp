#pragma once

#include <Foundation/Foundation.hpp>

#include <chrono>
#include <cstdlib>
#include <format>
#include <map>
#include <string>

namespace SFT::Foundation {

    /// True when `STURDY_PERF_LOG` is set: the engine's opt-in frame-cost logging. Cached after the first call.
    [[nodiscard]] inline bool perf_log_enabled() noexcept {
        static const bool enabled = std::getenv("STURDY_PERF_LOG") != nullptr;
        return enabled;
    }

    /// Adds the lifetime of this object to `name` (and one call to `name#`) in the thread's `tag` report: for code called many times per frame
    /// from many places, where consecutive marks cannot attribute time. Reported through the same `PerfPhases::flush` of that tag.
    class PerfScope;

    /// Wall time between consecutive `mark()` calls on one thread, summed per name and logged as `<tag> name=avg_ms ...` (average per
    /// `flush()` call) every `frames_per_report` flushes. Costs one cached-bool test per call when `STURDY_PERF_LOG` is unset.
    ///
    /// Use one `tag` per subsystem ("PERFMAIN", "PERFUI"); state is per thread and per tag, so a subsystem that runs on several threads
    /// reports each thread separately.
    class PerfPhases {
      public:
        explicit PerfPhases(const char *tag, u32 frames_per_report = 2000) noexcept
            : tag_(tag), frames_per_report_(frames_per_report), on_(perf_log_enabled()),
              last_(on_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}

        /// Charges the time since the previous mark (or construction) to `name`.
        void mark(const char *name) {
            if (!on_) {
                return;
            }
            const auto now = std::chrono::steady_clock::now();
            state(tag_).sums[name] += std::chrono::duration<f64, std::milli>(now - last_).count();
            last_ = now;
        }

        /// Adds `value` to the counter `name`, reported as a per-frame average like the phases (draw counts, pixel areas).
        void add(const char *name, f64 value) {
            if (on_) {
                state(tag_).sums[name] += value;
            }
        }

        /// Restarts the clock without charging anyone: for time spent in code that reports its own phases.
        void skip() {
            if (on_) {
                last_ = std::chrono::steady_clock::now();
            }
        }

        /// Ends one frame; logs and resets the averages every `frames_per_report` frames. `extra` is appended to the line.
        void flush(const std::string &extra = {}) {
            if (!on_) {
                return;
            }
            State &s = state(tag_);
            if (++s.frames < frames_per_report_) {
                return;
            }
            std::string line;
            for (const auto &[name, total] : s.sums) {
                line += std::format(" {}={:.4f}", name, total / static_cast<f64>(s.frames));
            }
            log_warn("{}{}{}", tag_, line, extra);
            s.sums.clear();
            s.frames = 0;
        }

      private:
        friend class PerfScope;
        struct State {
            std::map<std::string, f64> sums;
            u32 frames = 0;
        };
        static State &state(const char *tag) {
            thread_local std::map<std::string, State> by_tag;
            return by_tag[tag];
        }

        const char *tag_;
        u32 frames_per_report_;
        bool on_;
        std::chrono::steady_clock::time_point last_;
    };

    class PerfScope {
      public:
        PerfScope(const char *tag, const char *name) noexcept
            : tag_(tag), name_(name), on_(perf_log_enabled()),
              start_(on_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
        ~PerfScope() {
            if (on_) {
                auto &sums = PerfPhases::state(tag_).sums;
                sums[std::string{"scope:"} + name_] += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start_).count();
                sums[std::string{"calls:"} + name_] += 1.0;
            }
        }
        PerfScope(const PerfScope &) = delete;
        PerfScope &operator=(const PerfScope &) = delete;

      private:
        const char *tag_;
        const char *name_;
        bool on_;
        std::chrono::steady_clock::time_point start_;
    };

} // namespace SFT::Foundation
