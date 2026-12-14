#pragma once

// Converting between the engine's clock and OpenXR time (`XR_KHR_convert_timespec_time`, `XR_KHR_win32_convert_performance_counter_time`).
//
// OpenXR time is an opaque nanosecond count the runtime owns; everything else on the machine (gaze samples, input events, frame pacing, audio) uses the operating
// system's monotonic clock. Without a conversion those cannot be compared, and a gaze sample's age cannot be known. The engine's clock is
// `std::chrono::steady_clock`: `CLOCK_MONOTONIC` on Linux and macOS (what the timespec extension converts) and the performance counter on Windows (what the Win32
// extension converts).

#include <XR/Session.hpp>

namespace SFT::XR {

    class TimeConverter {
      public:
        /// Resolves the conversion functions for this platform.
        ///
        /// @param instance An instance with the platform's conversion extension enabled (`Features::convert_timespec_time` or `convert_win32_performance_counter`).
        ///
        /// @return The converter, or `Unsupported` when the runtime offers no conversion (then times from the two clocks cannot be related).
        [[nodiscard]] static Expected<TimeConverter> create(const Instance &instance);

        /// An engine-clock time as OpenXR time.
        ///
        /// @param engine_ns Nanoseconds on `std::chrono::steady_clock`'s epoch.
        [[nodiscard]] Expected<i64> to_xr_time(i64 engine_ns) const;

        /// OpenXR time as the engine clock.
        ///
        /// @param xr_time OpenXR time.
        [[nodiscard]] Expected<i64> to_engine_ns(i64 xr_time) const;

        /// The current moment as OpenXR time.
        [[nodiscard]] Expected<i64> now() const;

      private:
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        // Stored as opaque function pointers: the typed signatures live in openxr_platform.h, which only Time.cpp includes.
        PFN_xrVoidFunction to_xr_ = nullptr;
        PFN_xrVoidFunction from_xr_ = nullptr;
    };

} // namespace SFT::XR
