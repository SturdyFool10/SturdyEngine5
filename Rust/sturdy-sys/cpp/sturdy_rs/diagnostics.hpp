// Native-GPU-handle interop, extended GPU inventory/capabilities, window diagnostics, log-sink,
// and task-scheduler shim. See `sturdy-sys/src/diagnostics.rs` for the bridge this backs and the
// doc comments describing lifetimes/threading rules of everything declared here.
#pragma once

#include <cstdint>
#include <memory>
#include <utility>

#include <rust/cxx.h>

#include <Async/Scheduler.hpp>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::diagnostics {

    // cxx's generated bridge code fully-qualifies `EngineView` as `sturdy_rs::diagnostics::EngineView`
    // (the bridge module's own namespace) even though the Rust side spells it
    // `type EngineView = crate::ffi::EngineView;`; without a local alias that qualified name would
    // not resolve to the root bridge's `sturdy_rs::EngineView` (declared in shim.hpp).
    using EngineView = ::sturdy_rs::EngineView;

    struct NativeVulkanHandles;
    struct NativeD3D12Handles;
    struct NativeWebGpuHandles;
    struct GpuCapabilities;
    struct PhysicalGpuInfo;
    struct WindowInfo;
    struct FrameTimings;
    enum class NativeWindowSystem : std::uint8_t;
    struct NativeWindowHandleInfo;
    struct LogSink;
    struct LogRecordSink;
    struct SchedulerTask;
    enum class LogLevel : std::uint8_t;

    // -- Native GPU handle interop ---------------------------------------------------------------

    bool native_vulkan_available(EngineView &engine) noexcept;
    bool native_vulkan_handles(EngineView &engine, NativeVulkanHandles &out) noexcept;
    bool native_d3d12_available(EngineView &engine) noexcept;
    bool native_d3d12_handles(EngineView &engine, NativeD3D12Handles &out) noexcept;
    bool native_webgpu_available(EngineView &engine) noexcept;
    bool native_webgpu_handles(EngineView &engine, NativeWebGpuHandles &out) noexcept;

    // -- Extended GPU inventory & capabilities ----------------------------------------------------

    bool gpu_capabilities(const EngineView &engine, GpuCapabilities &out) noexcept;
    struct HostVisibleMemory;
    HostVisibleMemory host_visible_memory(const EngineView &engine) noexcept;
    std::uint32_t gpu_inventory_count(const EngineView &engine) noexcept;
    bool gpu_inventory_get(const EngineView &engine, std::uint32_t index, PhysicalGpuInfo &out);

    // -- Window diagnostics -----------------------------------------------------------------------

    std::uint32_t window_count(const EngineView &engine) noexcept;
    bool window_snapshot(const EngineView &engine, std::uint32_t index, WindowInfo &out) noexcept;
    bool window_primary(const EngineView &engine, WindowInfo &out) noexcept;
    FrameTimings frame_timings(const EngineView &engine, std::uint64_t window_id);
    bool backend_allows_async_presentation(const EngineView &engine);
    bool window_native_handle(EngineView &engine, NativeWindowHandleInfo &out) noexcept;
    bool window_find(const EngineView &engine, std::uint64_t window_id, WindowInfo &out) noexcept;

    // -- Process-wide log sink --------------------------------------------------------------------

    std::uint64_t log_add_sink(rust::Box<LogSink> sink);
    void log_remove_sink(std::uint64_t id) noexcept;
    void log_set_level(std::uint8_t level) noexcept;
    void log_set_console_enabled(bool enabled) noexcept;
    void log_message(std::uint8_t level, rust::Str message) noexcept;
    std::uint64_t log_add_record_sink(rust::Box<LogRecordSink> sink);
    void log_message_at(std::uint8_t level, rust::Str message, rust::Str file, std::uint32_t line, rust::Str function) noexcept;

    // -- Engine stack traces ----------------------------------------------------------------------

    struct TraceFrame;

    void trace_set_detail(std::uint8_t detail) noexcept;
    std::uint8_t trace_detail() noexcept;
    void trace_set_call_site(rust::Str language, rust::Str file, std::uint32_t line, std::uint32_t column, rust::Str function) noexcept;
    void trace_clear_call_site() noexcept;
    void trace_capture() noexcept;
    rust::Vec<TraceFrame> last_error_trace();
    rust::String last_error_trace_text();
    bool trace_install_crash_handler(rust::Str log_path) noexcept;

    // -- Process-wide task scheduler --------------------------------------------------------------

    /// Wraps `SFT::Async::TaskHandle<void>` (a template cxx cannot bind directly) so the scheduler
    /// can hand a spawned task back to Rust as an opaque, owned pointer.
    class TaskHandle {
      public:
        explicit TaskHandle(SFT::Async::TaskHandle<void> handle) noexcept : handle_(std::move(handle)) {}

        [[nodiscard]] bool is_done() const noexcept { return handle_.is_done(); }
        void wait() const noexcept { handle_.wait(); }

      private:
        SFT::Async::TaskHandle<void> handle_;
    };

    struct RamStack;
    struct RamUsage;
    struct RamMeasure;

    void ram_track_current_thread(rust::Str name) noexcept;
    void prewarm_graphics(rust::Str app_name);
    RamStack ram_current_stack();
    RamUsage ram_usage();
    rust::String ram_report();
    std::uint64_t ram_register_account(rust::Str name, rust::Box<RamMeasure> measure);
    void ram_unregister_account(std::uint64_t id) noexcept;

    std::uint32_t scheduler_worker_count() noexcept;
    bool scheduler_is_running() noexcept;
    std::unique_ptr<TaskHandle> scheduler_spawn(rust::Box<SchedulerTask> task, bool heavy);
    void run_on_main_thread(rust::Box<SchedulerTask> task);
    rust::Vec<std::uint32_t> ranked_logical_cores();
    rust::Vec<std::uint32_t> ranked_physical_cores();
    bool task_handle_is_done(const TaskHandle &handle) noexcept;
    void task_handle_wait(const TaskHandle &handle) noexcept;

} // namespace sturdy_rs::diagnostics
