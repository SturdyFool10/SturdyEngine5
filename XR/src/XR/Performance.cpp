#include <XR/Performance.hpp>

#include <cmath>

namespace SFT::XR {

    namespace {

        [[nodiscard]] XrPerfSettingsDomainEXT to_xr(PerfDomain domain) noexcept { return domain == PerfDomain::Cpu ? XR_PERF_SETTINGS_DOMAIN_CPU_EXT : XR_PERF_SETTINGS_DOMAIN_GPU_EXT; }

        [[nodiscard]] XrPerfSettingsLevelEXT to_xr(PerfLevel level) noexcept {
            switch (level) {
                case PerfLevel::PowerSavings: return XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT;
                case PerfLevel::SustainedLow: return XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT;
                case PerfLevel::SustainedHigh: return XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
                case PerfLevel::Boost: return XR_PERF_SETTINGS_LEVEL_BOOST_EXT;
            }
            return XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
        }

    } // namespace

    ThermalLevel thermal_level_from_xr(i32 level) noexcept {
        if (level >= XR_PERF_SETTINGS_NOTIF_LEVEL_IMPAIRED_EXT) {
            return ThermalLevel::Impaired;
        }
        if (level >= XR_PERF_SETTINGS_NOTIF_LEVEL_WARNING_EXT) {
            return ThermalLevel::Warning;
        }
        return ThermalLevel::Normal;
    }

    Expected<Performance> Performance::create(const Instance &instance, const Session &session) {
        Performance performance;
        if (instance.features().performance_settings) {
            performance.set_level_ = instance.function<PFN_xrPerfSettingsSetPerformanceLevelEXT>("xrPerfSettingsSetPerformanceLevelEXT");
        }
        if (instance.features().thermal_query) {
            performance.thermal_ = instance.function<PFN_xrThermalGetTemperatureTrendEXT>("xrThermalGetTemperatureTrendEXT");
        }
        if (performance.set_level_ == nullptr && performance.thermal_ == nullptr) {
            return fail(ErrorKind::Unsupported, "neither XR_EXT_performance_settings nor XR_EXT_thermal_query is available");
        }
        performance.api_ = &session.api();
        performance.instance_ = session.instance_handle();
        performance.session_ = session.handle();
        return performance;
    }

    Expected<void> Performance::set_level(PerfDomain domain, PerfLevel level) const {
        if (set_level_ == nullptr) {
            return fail(ErrorKind::Unsupported, "XR_EXT_performance_settings is not available");
        }
        if (const XrResult result = set_level_(session_, to_xr(domain), to_xr(level)); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrPerfSettingsSetPerformanceLevelEXT"));
        }
        return {};
    }

    Expected<ThermalTrend> Performance::thermal_trend(PerfDomain domain) const {
        if (thermal_ == nullptr) {
            return fail(ErrorKind::Unsupported, "XR_EXT_thermal_query is not available");
        }
        XrPerfSettingsNotificationLevelEXT level = XR_PERF_SETTINGS_NOTIF_LEVEL_NORMAL_EXT;
        f32 headroom = 0.0f;
        f32 slope = 0.0f;
        if (const XrResult result = thermal_(session_, to_xr(domain), &level, &headroom, &slope); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrThermalGetTemperatureTrendEXT"));
        }
        ThermalTrend trend;
        trend.level = thermal_level_from_xr(static_cast<i32>(level));
        trend.headroom = std::isfinite(headroom) ? headroom : 0.0f;
        trend.slope = std::isfinite(slope) ? slope : 0.0f;
        return trend;
    }

} // namespace SFT::XR
