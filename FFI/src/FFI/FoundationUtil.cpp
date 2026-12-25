/// C ABI for the Foundation pieces a foreign host has a use for: the CPU's features and per-core topology, a stopwatch, a stall watchdog, and the
/// cache directory. All forwards to `Foundation/Cpu`, `Stopwatch`, `Watchdog` and `CacheDirectory`; this layer owns the handle tables (stopwatches and
/// watchdogs are objects with a lifetime) and turns C callbacks into the `std::function`s the watchdog takes.

#include <Foundation/Foundation.hpp>
#include <Foundation/Cpu/CoreMap.hpp>
#include <Foundation/Cpu/CpuId.hpp>
#include <Foundation/Cpu/CpuTopology.hpp>
#include <Foundation/Stopwatch.hpp>
#include <Foundation/Watchdog.hpp>
#include <Foundation/CacheDirectory.hpp>

#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace F = SFT::Foundation;
    namespace Cpu = SFT::Foundation::Cpu;

    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    [[nodiscard]] constexpr SturdyBool to_bool(bool value) noexcept { return value ? STURDY_TRUE : STURDY_FALSE; }

    [[nodiscard]] SturdyCpuCoreType convert(Cpu::CoreType type) noexcept {
        switch (type) {
        case Cpu::CoreType::Efficiency: return STURDY_CPU_CORE_EFFICIENCY;
        case Cpu::CoreType::Performance: return STURDY_CPU_CORE_PERFORMANCE;
        case Cpu::CoreType::Unknown: break;
        }
        return STURDY_CPU_CORE_UNKNOWN;
    }

    [[nodiscard]] SturdySimdLevel convert(Cpu::SimdLevel level) noexcept {
        switch (level) {
        case Cpu::SimdLevel::AVX: return STURDY_SIMD_AVX;
        case Cpu::SimdLevel::AVX2: return STURDY_SIMD_AVX2;
        case Cpu::SimdLevel::AVX512: return STURDY_SIMD_AVX512;
        case Cpu::SimdLevel::NEON: return STURDY_SIMD_NEON;
        case Cpu::SimdLevel::RVV: return STURDY_SIMD_RVV;
        case Cpu::SimdLevel::Scalar: break;
        }
        return STURDY_SIMD_SCALAR;
    }

    template <std::size_t N>
    void copy_text(char (&field)[N], std::string_view text) noexcept {
        const std::size_t length = std::min(text.size(), N - 1);
        std::memcpy(field, text.data(), length);
        field[length] = '\0';
    }

    struct Table {
        std::mutex mutex;
        std::map<std::uint64_t, F::Stopwatch> stopwatches;
        std::map<std::uint64_t, std::unique_ptr<F::Watchdog>> watchdogs;
        std::uint64_t next = 1;
    };

    /// Process-lifetime and never destroyed: a watchdog's thread may outlive static destruction.
    [[nodiscard]] Table &table() {
        static Table *instance = new Table();
        return *instance;
    }

    /// The watchdog behind a handle, kept alive for the call (it is destroyed only after the table's lock is released).
    [[nodiscard]] F::Watchdog *find_watchdog(SturdyWatchdog handle) {
        Table &tables = table();
        const std::scoped_lock lock{tables.mutex};
        const auto found = tables.watchdogs.find(handle.id);
        return found == tables.watchdogs.end() ? nullptr : found->second.get();
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_cpu_features(SturdyCpuFeatures *out_features) {
    return guarded([&]() -> SturdyResult {
        if (out_features == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        const Cpu::CpuFeatures &f = Cpu::features();
        SturdyCpuFeatures out{};
        out.sse = to_bool(f.sse);
        out.sse2 = to_bool(f.sse2);
        out.sse3 = to_bool(f.sse3);
        out.ssse3 = to_bool(f.ssse3);
        out.sse4_1 = to_bool(f.sse4_1);
        out.sse4_2 = to_bool(f.sse4_2);
        out.popcnt = to_bool(f.popcnt);
        out.avx = to_bool(f.avx);
        out.avx2 = to_bool(f.avx2);
        out.fma3 = to_bool(f.fma3);
        out.f16c = to_bool(f.f16c);
        out.bmi1 = to_bool(f.bmi1);
        out.bmi2 = to_bool(f.bmi2);
        out.avx512f = to_bool(f.avx512f);
        out.avx512bw = to_bool(f.avx512bw);
        out.avx512cd = to_bool(f.avx512cd);
        out.avx512dq = to_bool(f.avx512dq);
        out.avx512vl = to_bool(f.avx512vl);
        out.hybrid = to_bool(f.hybrid);
        out.os_supports_avx = to_bool(f.os_supports_avx);
        out.os_supports_avx512 = to_bool(f.os_supports_avx512);
        out.neon = to_bool(f.neon);
        out.sve = to_bool(f.sve);
        out.rvv = to_bool(f.rvv);
        out.best_simd_level = convert(Cpu::best_simd_level());
        copy_text(out.vendor, f.vendor_view());
        copy_text(out.brand, f.brand_view());
        *out_features = out;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_core_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        *out_count = static_cast<uint32_t>(Cpu::CoreMap::instance().core_count());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_physical_core_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        *out_count = static_cast<uint32_t>(Cpu::CoreMap::instance().physical_core_count());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_is_hybrid(SturdyBool *out_hybrid) {
    return guarded([&]() -> SturdyResult {
        if (out_hybrid == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        *out_hybrid = to_bool(Cpu::CoreMap::instance().is_hybrid());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_core(uint32_t logical_index, SturdyCpuCore *out_core) {
    return guarded([&]() -> SturdyResult {
        if (out_core == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        const Cpu::CoreMap &map = Cpu::CoreMap::instance();
        if (logical_index >= map.core_count()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "core index is past the core count");
        }
        const Cpu::CoreCapabilities &core = map.core(logical_index);
        SturdyCpuCore out{};
        out.l1d_bytes = core.l1d_bytes;
        out.l1i_bytes = core.l1i_bytes;
        out.l2_bytes = core.l2_bytes;
        out.l3_bytes = core.l3_bytes;
        out.x2apic_id = core.x2apic_id;
        out.logical_cpu = core.logical_cpu;
        out.processor_group = core.processor_group;
        out.physical_core = static_cast<uint32_t>(map.physical_core_of(logical_index));
        out.type = convert(core.type);
        out.extension_count = static_cast<uint32_t>(core.extensions.count());
        out.os_supports_avx = to_bool(core.os_supports_avx);
        out.os_supports_avx512 = to_bool(core.os_supports_avx512);
        out.per_thread_isa_detected = to_bool(core.per_thread_isa_detected);
        *out_core = out;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_current_core(SturdyCpuCoreType *out_type, uint32_t *out_x2apic_id) {
    return guarded([&]() -> SturdyResult {
        const Cpu::CurrentCore current = Cpu::current_core();
        if (out_type != nullptr) {
            *out_type = convert(current.type);
        }
        if (out_x2apic_id != nullptr) {
            *out_x2apic_id = current.x2apic_id;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_extension_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        *out_count = static_cast<uint32_t>(Cpu::IsaSet::extension_count);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_extension_name(uint32_t extension, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (extension >= Cpu::IsaSet::extension_count) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "extension index is past the extension count");
        }
        return copy_string_out(Cpu::extension_name(static_cast<Cpu::Extension>(extension)), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cpu_core_has_extension(uint32_t logical_index, uint32_t extension, SturdyBool *out_has) {
    return guarded([&]() -> SturdyResult {
        if (out_has == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        const Cpu::CoreMap &map = Cpu::CoreMap::instance();
        if (logical_index >= map.core_count() || extension >= Cpu::IsaSet::extension_count) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "core or extension index is out of range");
        }
        *out_has = to_bool(map.core(logical_index).has(static_cast<Cpu::Extension>(extension)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_stopwatch_create(SturdyStopwatch *out_stopwatch) {
    return guarded([&]() -> SturdyResult {
        if (out_stopwatch == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        Table &tables = table();
        const std::scoped_lock lock{tables.mutex};
        const std::uint64_t id = tables.next++;
        tables.stopwatches.emplace(id, F::Stopwatch{});
        out_stopwatch->id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_stopwatch_elapsed_seconds(SturdyStopwatch stopwatch, double *out_seconds) {
    return guarded([&]() -> SturdyResult {
        if (out_seconds == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        Table &tables = table();
        const std::scoped_lock lock{tables.mutex};
        const auto found = tables.stopwatches.find(stopwatch.id);
        if (found == tables.stopwatches.end()) {
            return set_error(STURDY_ERROR_INVALID_HANDLE, "no such stopwatch (destroyed?)");
        }
        *out_seconds = found->second.elapsed_seconds();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_stopwatch_elapsed_human(SturdyStopwatch stopwatch, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        std::string text;
        {
            Table &tables = table();
            const std::scoped_lock lock{tables.mutex};
            const auto found = tables.stopwatches.find(stopwatch.id);
            if (found == tables.stopwatches.end()) {
                return set_error(STURDY_ERROR_INVALID_HANDLE, "no such stopwatch (destroyed?)");
            }
            text = found->second.elapsed_human();
        }
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_stopwatch_restart(SturdyStopwatch stopwatch) {
    return guarded([&]() -> SturdyResult {
        Table &tables = table();
        const std::scoped_lock lock{tables.mutex};
        const auto found = tables.stopwatches.find(stopwatch.id);
        if (found == tables.stopwatches.end()) {
            return set_error(STURDY_ERROR_INVALID_HANDLE, "no such stopwatch (destroyed?)");
        }
        found->second = F::Stopwatch{};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_stopwatch_destroy(SturdyStopwatch stopwatch) {
    return guarded([&]() -> SturdyResult {
        Table &tables = table();
        const std::scoped_lock lock{tables.mutex};
        return tables.stopwatches.erase(stopwatch.id) != 0 ? STURDY_OK : set_error(STURDY_ERROR_INVALID_HANDLE, "no such stopwatch (destroyed?)");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_settings_init(SturdyWatchdogSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings must not be null");
        }
        *settings = SturdyWatchdogSettings{};
        settings->struct_size = sizeof(SturdyWatchdogSettings);
        settings->stall_seconds = 10.0;
        settings->poll_seconds = 0.25;
        settings->log = STURDY_TRUE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_create(const SturdyWatchdogSettings *settings, SturdyWatchdog *out_watchdog) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr || out_watchdog == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings and output pointer must not be null");
        }
        if (settings->struct_size < sizeof(SturdyWatchdogSettings)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "struct_size is smaller than this library's SturdyWatchdogSettings");
        }
        F::Watchdog::Config config;
        config.stall_seconds = settings->stall_seconds;
        config.poll_seconds = settings->poll_seconds;
        config.abort_after_seconds = settings->abort_after_seconds;
        if (settings->name != nullptr) {
            config.name = settings->name;
        }
        config.log = settings->log != STURDY_FALSE;
        void *const user_data = settings->user_data;
        if (const auto callback = settings->on_stall) {
            config.on_stall = [callback, user_data](const F::StallReport &report) {
                callback(report.stage != nullptr ? report.stage : "", report.seconds, report.count, user_data);
            };
        }
        if (const auto callback = settings->on_recover) {
            config.on_recover = [callback, user_data](F::f64 seconds) { callback(seconds, user_data); };
        }
        if (const auto callback = settings->on_abort) {
            config.on_abort = [callback, user_data](const F::StallReport &report) {
                callback(report.stage != nullptr ? report.stage : "", report.seconds, report.count, user_data);
            };
        }
        auto watchdog = std::make_unique<F::Watchdog>(std::move(config));
        Table &tables = table();
        const std::scoped_lock lock{tables.mutex};
        const std::uint64_t id = tables.next++;
        tables.watchdogs.emplace(id, std::move(watchdog));
        out_watchdog->id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_beat(SturdyWatchdog watchdog, const char *stage) {
    return guarded([&]() -> SturdyResult {
        F::Watchdog *found = find_watchdog(watchdog);
        if (found == nullptr) {
            return set_error(STURDY_ERROR_INVALID_HANDLE, "no such watchdog (destroyed?)");
        }
        found->beat(stage);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_suspend(SturdyWatchdog watchdog, SturdyBool suspended) {
    return guarded([&]() -> SturdyResult {
        F::Watchdog *found = find_watchdog(watchdog);
        if (found == nullptr) {
            return set_error(STURDY_ERROR_INVALID_HANDLE, "no such watchdog (destroyed?)");
        }
        found->suspend(suspended != STURDY_FALSE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_stalls(SturdyWatchdog watchdog, uint64_t *out_stalls) {
    return guarded([&]() -> SturdyResult {
        const F::Watchdog *found = find_watchdog(watchdog);
        if (found == nullptr || out_stalls == nullptr) {
            return set_error(STURDY_ERROR_INVALID_HANDLE, "no such watchdog (destroyed?), or a null output pointer");
        }
        *out_stalls = found->stalls();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_stalled(SturdyWatchdog watchdog, SturdyBool *out_stalled) {
    return guarded([&]() -> SturdyResult {
        const F::Watchdog *found = find_watchdog(watchdog);
        if (found == nullptr || out_stalled == nullptr) {
            return set_error(STURDY_ERROR_INVALID_HANDLE, "no such watchdog (destroyed?), or a null output pointer");
        }
        *out_stalled = to_bool(found->stalled());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_watchdog_destroy(SturdyWatchdog watchdog) {
    return guarded([&]() -> SturdyResult {
        std::unique_ptr<F::Watchdog> owned;
        {
            Table &tables = table();
            const std::scoped_lock lock{tables.mutex};
            const auto found = tables.watchdogs.find(watchdog.id);
            if (found == tables.watchdogs.end()) {
                return set_error(STURDY_ERROR_INVALID_HANDLE, "no such watchdog (destroyed?)");
            }
            owned = std::move(found->second);
            tables.watchdogs.erase(found);
        }
        // Destroyed outside the lock: joining the watchdog's thread waits for a callback that may be calling back into this ABI.
        owned.reset();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cache_set_root(const char *root) {
    return guarded([&]() -> SturdyResult {
        if (root == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "root must not be null (pass an empty string to clear it)");
        }
        F::set_cache_root(std::filesystem::path{root});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cache_root(char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const auto root = F::cache_root();
        if (!root) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "no cache root is configured");
        }
        return copy_string_out(root->generic_string(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_cache_subdirectory(const char *name, const char *legacy_default, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
        }
        const std::filesystem::path directory = F::cache_subdirectory(name, std::filesystem::path{legacy_default != nullptr ? legacy_default : ""});
        return copy_string_out(directory.generic_string(), buffer, capacity, out_length);
    });
}

} // extern "C"
