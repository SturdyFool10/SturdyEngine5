#include <XR/Time.hpp>

#include <chrono>

// The platform-specific signatures come from openxr_platform.h; the definitions that expose them are compile definitions of the XR target
// (XR_USE_TIMESPEC off Windows, XR_USE_PLATFORM_WIN32 on it), because the module-mode build hoists includes.
#include <openxr/openxr_platform.h>

namespace SFT::XR {

    namespace {

        [[nodiscard]] i64 steady_now_ns() noexcept {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

    } // namespace

#if defined(XR_USE_PLATFORM_WIN32)

    Expected<TimeConverter> TimeConverter::create(const Instance &instance) {
        if (!instance.features().convert_win32_performance_counter) {
            return fail(ErrorKind::Unsupported, "XR_KHR_win32_convert_performance_counter_time is not enabled (the runtime does not offer it, or it was disabled)");
        }
        TimeConverter converter;
        converter.to_xr_ = instance.proc("xrConvertWin32PerformanceCounterToTimeKHR");
        converter.from_xr_ = instance.proc("xrConvertTimeToWin32PerformanceCounterKHR");
        if (converter.to_xr_ == nullptr || converter.from_xr_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime does not provide the Win32 performance-counter time conversion (XR_KHR_win32_convert_performance_counter_time)");
        }
        converter.api_ = &instance.api();
        converter.instance_ = instance.handle();
        return converter;
    }

    namespace {
        [[nodiscard]] i64 counter_frequency() noexcept {
            static const i64 frequency = [] {
                LARGE_INTEGER value;
                QueryPerformanceFrequency(&value);
                return static_cast<i64>(value.QuadPart);
            }();
            return frequency;
        }
    } // namespace

    Expected<i64> TimeConverter::to_xr_time(i64 engine_ns) const {
        // steady_clock on Windows counts the performance counter; ticks = ns * frequency / 1e9 without overflowing for any realistic uptime.
        const i64 frequency = counter_frequency();
        LARGE_INTEGER counter;
        counter.QuadPart = (engine_ns / 1'000'000'000) * frequency + ((engine_ns % 1'000'000'000) * frequency) / 1'000'000'000;
        XrTime time = 0;
        if (const XrResult result = reinterpret_cast<PFN_xrConvertWin32PerformanceCounterToTimeKHR>(to_xr_)(instance_, &counter, &time); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrConvertWin32PerformanceCounterToTimeKHR"));
        }
        return time;
    }

    Expected<i64> TimeConverter::to_engine_ns(i64 xr_time) const {
        LARGE_INTEGER counter;
        if (const XrResult result = reinterpret_cast<PFN_xrConvertTimeToWin32PerformanceCounterKHR>(from_xr_)(instance_, xr_time, &counter); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrConvertTimeToWin32PerformanceCounterKHR"));
        }
        const i64 frequency = counter_frequency();
        const i64 ticks = counter.QuadPart;
        return (ticks / frequency) * 1'000'000'000 + ((ticks % frequency) * 1'000'000'000) / frequency;
    }

#else

    Expected<TimeConverter> TimeConverter::create(const Instance &instance) {
        if (!instance.features().convert_timespec_time) {
            return fail(ErrorKind::Unsupported, "XR_KHR_convert_timespec_time is not enabled (the runtime does not offer it, or it was disabled)");
        }
        TimeConverter converter;
        converter.to_xr_ = instance.proc("xrConvertTimespecTimeToTimeKHR");
        converter.from_xr_ = instance.proc("xrConvertTimeToTimespecTimeKHR");
        if (converter.to_xr_ == nullptr || converter.from_xr_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime does not provide the timespec time conversion (XR_KHR_convert_timespec_time)");
        }
        converter.api_ = &instance.api();
        converter.instance_ = instance.handle();
        return converter;
    }

    Expected<i64> TimeConverter::to_xr_time(i64 engine_ns) const {
        timespec spec;
        spec.tv_sec = static_cast<time_t>(engine_ns / 1'000'000'000);
        spec.tv_nsec = static_cast<long>(engine_ns % 1'000'000'000);
        XrTime time = 0;
        if (const XrResult result = reinterpret_cast<PFN_xrConvertTimespecTimeToTimeKHR>(to_xr_)(instance_, &spec, &time); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrConvertTimespecTimeToTimeKHR"));
        }
        return time;
    }

    Expected<i64> TimeConverter::to_engine_ns(i64 xr_time) const {
        timespec spec;
        if (const XrResult result = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(from_xr_)(instance_, xr_time, &spec); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrConvertTimeToTimespecTimeKHR"));
        }
        return static_cast<i64>(spec.tv_sec) * 1'000'000'000 + static_cast<i64>(spec.tv_nsec);
    }

#endif

    Expected<i64> TimeConverter::now() const { return to_xr_time(steady_now_ns()); }

} // namespace SFT::XR
