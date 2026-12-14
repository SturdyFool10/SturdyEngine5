#pragma once

// `XR_EXT_performance_settings` and `XR_EXT_thermal_query`: tell the runtime how hard the app wants the CPU and GPU to run (a menu does not need boost; a heavy scene
// does), hear when the headset is getting hot, and read the temperature trend. On a standalone headset this is the difference between a steady frame rate and
// throttling; on a PC runtime most of it is a no-op, so every call is allowed to be ignored.

#include <XR/Session.hpp>

namespace SFT::XR {

    enum class PerfDomain : u32 { Cpu, Gpu };

    enum class PerfLevel : u32 {
        /// Lowest power: static content, menus.
        PowerSavings,
        /// Low sustained: the runtime keeps this indefinitely without throttling.
        SustainedLow,
        /// High sustained: what a normal scene should ask for.
        SustainedHigh,
        /// Highest clocks, for short bursts only; the runtime throttles it.
        Boost,
    };

    enum class ThermalLevel : u32 {
        Normal,
        /// Reduce load now before the runtime has to (lower resolution, effects).
        Warning,
        /// The runtime is already limiting performance.
        Impaired,
    };

    /// The runtime telling the application the thermal level of a domain moved (`XrEventDataPerfSettingsEXT`).
    struct PerfNotification {
        PerfDomain domain = PerfDomain::Cpu;
        ThermalLevel from = ThermalLevel::Normal;
        ThermalLevel to = ThermalLevel::Normal;
    };

    struct ThermalTrend {
        ThermalLevel level = ThermalLevel::Normal;
        /// How far below the limit the device is, in the runtime's normalised units (0 at the limit; negative when over); NaN-free.
        f32 headroom = 0.0f;
        /// The rate headroom is changing at, per second (negative: heating up).
        f32 slope = 0.0f;
    };

    class Performance {
      public:
        Performance() noexcept = default;

        /// @param instance Instance; `XR_EXT_performance_settings` and/or `XR_EXT_thermal_query` enabled.
        /// @param session The session (must outlive this object).
        ///
        /// @return The object, or `Unsupported` if neither extension is available.
        [[nodiscard]] static Expected<Performance> create(const Instance &instance, const Session &session);

        [[nodiscard]] bool can_set_levels() const noexcept { return set_level_ != nullptr; }
        [[nodiscard]] bool can_query_thermal() const noexcept { return thermal_ != nullptr; }

        /// Asks for a performance level for one domain.
        ///
        /// @param domain CPU or GPU.
        /// @param level The level.
        ///
        /// @return Success, `Unsupported` without the extension, or the runtime's error (a runtime may refuse a level it cannot give).
        [[nodiscard]] Expected<void> set_level(PerfDomain domain, PerfLevel level) const;

        /// @param domain CPU or GPU.
        /// @return The thermal state, `Unsupported` without the extension, or the runtime's error.
        [[nodiscard]] Expected<ThermalTrend> thermal_trend(PerfDomain domain) const;

      private:
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSession session_ = XR_NULL_HANDLE;
        PFN_xrPerfSettingsSetPerformanceLevelEXT set_level_ = nullptr;
        PFN_xrThermalGetTemperatureTrendEXT thermal_ = nullptr;
    };

    /// Maps an `XrPerfSettingsNotificationLevelEXT` value (normal / warning / impaired) to `ThermalLevel`; anything at or above a threshold maps to that level, anything below warning is `Normal`.
    [[nodiscard]] ThermalLevel thermal_level_from_xr(i32 level) noexcept;

} // namespace SFT::XR
