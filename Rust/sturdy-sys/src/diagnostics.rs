//! Native-GPU-handle interop, extended GPU inventory/capabilities, window diagnostics, a
//! process-wide log sink, and a minimal binding to the engine's worker-pool scheduler.
//!
//! Everything tied to a running engine reuses `EngineView` from the root bridge
//! (`crate::ffi::EngineView`). The log sink and the task scheduler are process-wide singletons
//! (spdlog's default logger and `SFT::Async::Scheduler` both live outside any single `Engine`, and
//! the scheduler is already started/stopped by the engine's own application lifecycle), so their
//! functions take no `EngineView` at all.

#[cxx::bridge(namespace = "sturdy_rs::diagnostics")]
pub mod ffi {
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum LogLevel {
        Trace,
        Debug,
        Info,
        Warn,
        Error,
        Critical,
    }

    /// Raw Vulkan handles for the engine's active device.
    ///
    /// Every field is a native handle reinterpreted as an integer (`VkInstance`, `VkPhysicalDevice`,
    /// `VkDevice`, `VkQueue`); the caller is expected to already know what to do with one (e.g. via
    /// `ash` or another Vulkan binding used against the same device). All of them are **borrowed**:
    /// they are owned by the engine's renderer and must not be destroyed, and must not be used after
    /// the `Engine`/its `GameLogic` callback returns or the renderer is torn down. Only populated
    /// when the active backend is Vulkan *and* the running engine was started with native access
    /// enabled (`RendererFeatureRequest::enable_native_access_extension` on the C++ side); otherwise
    /// every accessor here reports unavailable.
    #[derive(Debug, Clone, Copy, Default)]
    struct NativeVulkanHandles {
        /// `VkInstance`.
        instance: u64,
        /// `VkPhysicalDevice`.
        physical_device: u64,
        /// `VkDevice`.
        device: u64,
        /// The engine's own primary graphics `VkQueue`.
        graphics_queue: u64,
        /// Queue family index backing `graphics_queue`.
        graphics_queue_family: u32,
    }

    /// Raw D3D12 handles for the engine's active device (Windows/D3D12 backend only). Same
    /// borrowed-lifetime and opt-in rules as [`NativeVulkanHandles`].
    #[derive(Debug, Clone, Copy, Default)]
    struct NativeD3D12Handles {
        /// `IDXGIFactory6*`.
        factory: u64,
        /// `IDXGIAdapter4*`.
        adapter: u64,
        /// `ID3D12Device*`.
        device: u64,
        /// `ID3D12CommandQueue*` (primary graphics queue).
        graphics_queue: u64,
    }

    /// Raw WebGPU handles for the engine's active device (WebGPU/Dawn backend only, i.e. the
    /// `webgpu` Cargo feature). Same borrowed-lifetime and opt-in rules as
    /// [`NativeVulkanHandles`]/[`NativeD3D12Handles`], except there is only one queue to report —
    /// WebGPU has no separate graphics/compute/transfer queues to distinguish, matching the
    /// reference C API's own `SturdyWebGpuHandles` (`FFI/src/FFI/Sturdy.h`), which this mirrors.
    /// Cast each field to its `webgpu.h` type (`WGPUInstance`/`WGPUAdapter`/`WGPUDevice`/
    /// `WGPUQueue`).
    #[derive(Debug, Clone, Copy, Default)]
    struct NativeWebGpuHandles {
        /// `WGPUInstance`.
        instance: u64,
        /// `WGPUAdapter`.
        adapter: u64,
        /// `WGPUDevice`.
        device: u64,
        /// `WGPUQueue`, the one queue every WebGPU device exposes.
        queue: u64,
    }

    /// Capability flags of the engine's currently selected GPU/backend.
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    struct GpuCapabilities {
        multithreaded_command_recording: bool,
        async_compute: bool,
        raytracing: bool,
        mesh_shaders: bool,
        bindless: bool,
        timeline_semaphores: bool,
        max_frames_in_flight: u32,
    }

    /// One entry of the engine's full GPU inventory (every GPU it discovered at startup, not just
    /// the one it selected — see `Engine::gpu()` in the `sturdy` crate for the selected device).
    #[derive(Debug, Clone, Default, PartialEq, Eq)]
    struct PhysicalGpuInfo {
        name: String,
        vendor: String,
        device_type: String,
        vendor_id: u32,
        device_id: u32,
        physical_device_id: String,
        /// The same discrete-GPU-preferring heuristic the engine's own adapter selection scores
        /// candidates with (`RHI::score_adapter` under `PowerPreference::HighPerformance`); higher
        /// is more preferred by that heuristic. Not a hardware benchmark score.
        preference_score: i64,
    }

    /// Diagnostic snapshot of one window not already covered by [`crate::ffi::FrameInfo`]:
    /// position, opacity, mouse-lock state and focus. Refreshed once per tick by the engine.
    #[derive(Debug, Clone, Copy, Default, PartialEq)]
    struct WindowInfo {
        window_id: u64,
        width: u32,
        height: u32,
        framebuffer_width: u32,
        framebuffer_height: u32,
        position_x: i32,
        position_y: i32,
        opacity: f32,
        mouse_locked: bool,
        focused: bool,
        maximized: bool,
        minimized: bool,
        /// Window-system UI scale (1.0 = 100%); changes when the window moves between displays.
        content_scale: f32,
        /// 0 unknown, 1 light, 2 dark.
        system_theme: u8,
    }

    /// Mirrors `SFT::WindowManager::NativeWindowSystem`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum NativeWindowSystem {
        #[default]
        Unknown,
        Win32,
        X11,
        Wayland,
        Cocoa,
        Web,
    }

    /// Raw native handles for a window. Both pointers are **borrowed** from the engine's window
    /// and valid only while that window lives (same rules as the GPU handles above). What
    /// `display`/`window` point at depends on `system`: X11 `Display*`/`Window` id, Wayland
    /// `wl_display*`/`wl_surface*`, Win32 `HINSTANCE`/`HWND`, Cocoa `NSWindow*`; on Web,
    /// `canvas_selector` names the canvas instead.
    #[derive(Debug, Clone, Default)]
    struct NativeWindowHandleInfo {
        system: NativeWindowSystem,
        display: u64,
        window: u64,
        /// Cocoa only: the window's content `NSView*` (what AppKit handle consumers want); `0` elsewhere.
        view: u64,
        canvas_selector: String,
    }

    /// One named timing in milliseconds.
    #[derive(Debug, Clone, Default)]
    struct TimingEntry {
        name: String,
        milliseconds: f64,
    }

    /// `SFT::Renderer::FrameTimingSnapshot` for the last completed frame of a surface.
    #[derive(Debug, Clone, Default)]
    struct FrameTimings {
        has_data: bool,
        gpu_passes: Vec<TimingEntry>,
        cpu_passes: Vec<TimingEntry>,
        cpu_stages: Vec<TimingEntry>,
    }

    /// One frame of an engine stack trace (see `trace_*` below). `kind` is the ordinal of
    /// `sturdy::diagnostics::TraceFrameKind`: 0 native machine frame, 1 named engine scope,
    /// 2 the foreign (Rust) call site announced with `trace_set_call_site`, 3 an engine scope an
    /// exception unwound through.
    #[derive(Debug, Clone, Default)]
    struct TraceFrame {
        kind: u32,
        /// Absolute instruction address (native frames).
        address: u64,
        /// Address relative to the load base of `module`. Stable across runs: feed it to
        /// `addr2line`/`llvm-symbolizer` together with the module's debug info to symbolize a
        /// frame the process itself could not.
        module_offset: u64,
        line: u32,
        column: u32,
        function: String,
        file: String,
        /// Native frames: the executable or library path. Foreign frames: the language tag.
        module: String,
    }

    /// One thread's stack: the pages backed by RAM, the address space reserved, and (for the calling thread only) the current depth.
    #[derive(Debug, Clone, Default, PartialEq, Eq)]
    struct RamStack {
        name: String,
        thread_id: u64,
        reserved_bytes: u64,
        committed_bytes: u64,
        depth_bytes: u64,
        depth_valid: bool,
        measured: bool,
    }

    /// A named share of the heap, reported by whoever registered it.
    #[derive(Debug, Clone, Default, PartialEq, Eq)]
    struct RamAccount {
        name: String,
        bytes: u64,
    }

    /// A snapshot of the process's RAM: heaps, registered stacks and the OS resident set.
    #[derive(Debug, Clone, Default, PartialEq, Eq)]
    struct RamUsage {
        mimalloc_bytes: u64,
        system_heap_in_use_bytes: u64,
        system_heap_committed_bytes: u64,
        system_heap_measured: bool,
        resident_bytes: u64,
        os_thread_count: u64,
        stacks: Vec<RamStack>,
        accounts: Vec<RamAccount>,
    }

    /// How the CPU can reach the GPU's memory.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum HostVisibleMemoryKind {
        /// Fast memory is behind the bus and the CPU cannot map it; uploads are staged.
        #[default]
        None,
        /// A small CPU-mappable window (about 256 MiB) without Resizable BAR; not used.
        SmallAperture,
        /// Resizable BAR (Vulkan) or the GPU upload heap (D3D12): the CPU writes the GPU's memory directly.
        ResizableBar,
        /// One memory for CPU and GPU (an integrated GPU, Apple silicon).
        Unified,
    }

    /// Whether Resizable BAR (or unified memory) is in use on the engine's GPU.
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    struct HostVisibleMemory {
        kind: HostVisibleMemoryKind,
        /// Size of the CPU-mappable fast memory; zero when the backend cannot say.
        bytes: u64,
        /// The engine uses it (device-local buffers are written directly, per-frame GPU-read data lives in fast memory).
        usable: bool,
    }

    extern "Rust" {
        type RamMeasure;
        fn ram_measure_call(measure: &RamMeasure) -> u64;
    }

    extern "Rust" {
        type LogSink;
        type LogRecordSink;
        type SchedulerTask;

        fn log_sink_call(sink: &LogSink, level: LogLevel, message: &[u8]);
        #[allow(clippy::too_many_arguments)]
        fn log_record_sink_call(
            sink: &LogRecordSink,
            level: LogLevel,
            message: &[u8],
            file: &[u8],
            line: u32,
            function: &[u8],
            thread_id: u64,
        );
        fn scheduler_task_run(task: &mut SchedulerTask);
    }

    unsafe extern "C++" {
        include!("sturdy_rs/shim.hpp");
        include!("sturdy_rs/diagnostics.hpp");

        /// `SFT::Engine::Engine`, aliasing the root bridge's opaque type. The `#[namespace]`
        /// override is required: without it cxx derives this alias's `ExternType::Id` from *this*
        /// bridge's own namespace (`sturdy_rs::diagnostics::EngineView`) instead of the root
        /// bridge's actual identity (`sturdy_rs::EngineView`), and fails `verify_extern_type`.
        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;

        /// Wraps `SFT::Async::TaskHandle<void>`; returned by `scheduler_spawn`.
        type TaskHandle;

        // -- Native GPU handle interop -------------------------------------------------------

        fn native_vulkan_available(engine: Pin<&mut EngineView>) -> bool;
        fn native_vulkan_handles(engine: Pin<&mut EngineView>, out: &mut NativeVulkanHandles) -> bool;
        fn native_d3d12_available(engine: Pin<&mut EngineView>) -> bool;
        fn native_d3d12_handles(engine: Pin<&mut EngineView>, out: &mut NativeD3D12Handles) -> bool;
        fn native_webgpu_available(engine: Pin<&mut EngineView>) -> bool;
        fn native_webgpu_handles(engine: Pin<&mut EngineView>, out: &mut NativeWebGpuHandles) -> bool;

        // -- Extended GPU inventory & capabilities ---------------------------------------------

        fn gpu_capabilities(engine: &EngineView, out: &mut GpuCapabilities) -> bool;
        /// Whether Resizable BAR (or unified memory) is in use on the active GPU. `None` before a device exists.
        fn host_visible_memory(engine: &EngineView) -> HostVisibleMemory;
        fn gpu_inventory_count(engine: &EngineView) -> u32;
        fn gpu_inventory_get(engine: &EngineView, index: u32, out: &mut PhysicalGpuInfo) -> bool;

        // -- Window diagnostics -----------------------------------------------------------------

        fn window_count(engine: &EngineView) -> u32;
        fn window_snapshot(engine: &EngineView, index: u32, out: &mut WindowInfo) -> bool;
        fn window_primary(engine: &EngineView, out: &mut WindowInfo) -> bool;
        fn window_find(engine: &EngineView, window_id: u64, out: &mut WindowInfo) -> bool;
        /// Per-pass GPU/CPU timings of the last completed frame of `window_id`'s surface.
        fn frame_timings(engine: &EngineView, window_id: u64) -> FrameTimings;
        fn backend_allows_async_presentation(engine: &EngineView) -> bool;
        /// Native handles of the primary window; `false` if there is no primary window or the
        /// platform can't report them.
        fn window_native_handle(engine: Pin<&mut EngineView>, out: &mut NativeWindowHandleInfo) -> bool;

        // -- Process-wide log sink ----------------------------------------------------------------

        /// Registers `sink` to run for every subsequent log message, on top of the engine's own
        /// sinks. Safe from any thread at any point, including before the engine starts. Returns an
        /// id for `log_remove_sink`.
        fn log_add_sink(sink: Box<LogSink>) -> u64;
        /// Unregisters a sink added by `log_add_sink`; an unknown/already-removed id is a no-op.
        fn log_remove_sink(id: u64);
        /// Minimum severity the engine logs (`LogLevel` ordinal), effective immediately for every sink.
        fn log_set_level(level: u8);
        /// Turns the engine's own console output on/off; file log and registered sinks are untouched.
        fn log_set_console_enabled(enabled: bool);
        /// Writes one message into the engine's log (`LogLevel` ordinal; trace/debug/info all land at the engine's lowest severity).
        /// Rust code in this workspace reports through this instead of printing, so the message reaches the same console, log file
        /// and sinks as the engine's own.
        fn log_message(level: u8, message: &str);
        /// Like `log_add_sink`, but the sink is also told where each message was logged from (see `log_record_sink_call`).
        fn log_add_record_sink(sink: Box<LogRecordSink>) -> u64;
        /// `log_message` with an explicit origin: `file` (resolved like any other, so an absolute path under a project root becomes
        /// project-relative), `line` and `function`. An empty `file` means the origin is unknown.
        fn log_message_at(level: u8, message: &str, file: &str, line: u32, function: &str);

        // -- Engine stack traces ----------------------------------------------------------------------
        //
        // Per-thread: a trace belongs to the thread that made the failing call, so read it on the
        // same thread right after the `Err` came back.

        /// How much future failures capture, process-wide: 0 off, 1 foreign call site + engine
        /// scopes, 2 additionally the native stack.
        fn trace_set_detail(detail: u8);
        fn trace_detail() -> u8;
        /// Tells the engine where this thread's Rust code is, so a failure raised deep in C++ can be
        /// traced back to a line of Rust. Sticky until replaced or cleared; cheap to repeat.
        fn trace_set_call_site(language: &str, file: &str, line: u32, column: u32, function: &str);
        fn trace_clear_call_site();
        /// Replaces this thread's trace with the stack at this call.
        fn trace_capture();
        /// This thread's most recent trace (the last engine failure's, or the last `trace_capture`),
        /// innermost first.
        fn last_error_trace() -> Vec<TraceFrame>;
        /// The same trace as readable text.
        fn last_error_trace_text() -> String;
        /// Installs crash handlers that print the crashing thread's engine scopes and native
        /// stack. `log_path` empty means stderr only. `false` where the platform has no hook.
        fn trace_install_crash_handler(log_path: &str) -> bool;

        // -- Process-wide task scheduler ------------------------------------------------------------

        /// Number of worker threads in the engine's task scheduler.
        fn scheduler_worker_count() -> u32;
        /// Whether the scheduler is currently running (it is started/stopped by the engine's own
        /// application lifecycle; this is a diagnostic, not something a caller starts/stops).
        fn scheduler_is_running() -> bool;
        /// Runs `task` once on the scheduler's worker pool. `heavy` hints a longer-running task so
        /// the scheduler can balance it differently from short "light" work.
        fn scheduler_spawn(task: Box<SchedulerTask>, heavy: bool) -> UniquePtr<TaskHandle>;
        /// Queues `task` to run on the main (window/event-loop) thread the next time the engine
        /// pumps it (once per frame). Runs immediately if already on the main thread's pump.
        fn run_on_main_thread(task: Box<SchedulerTask>);
        /// Logical core indices ranked fastest-first by the engine's topology detection.
        fn ranked_logical_cores() -> Vec<u32>;
        /// Physical core indices ranked fastest-first.
        fn ranked_physical_cores() -> Vec<u32>;
        fn task_handle_is_done(handle: &TaskHandle) -> bool;
        /// Blocks the calling thread until the task completes.
        fn task_handle_wait(handle: &TaskHandle);

        // -- RAM accounting -------------------------------------------------------------------------

        /// Registers the calling thread's stack under `name` so [`ram_usage`] includes it; the entry goes away when the thread exits.
        fn ram_track_current_thread(name: &str);
        /// Starts listing the machine's GPUs on a worker thread, before any engine exists; the engine takes the result when it starts.
        fn prewarm_graphics(app_name: &str);
        /// The calling thread's own stack, including its current depth.
        fn ram_current_stack() -> RamStack;
        /// Heaps, registered stacks, the OS resident set and named accounts, taken now.
        fn ram_usage() -> RamUsage;
        /// The same snapshot as readable text.
        fn ram_report() -> String;
        /// Claims a share of the heap named `name`; every snapshot calls `measure`. Returns an id for [`ram_unregister_account`].
        fn ram_register_account(name: &str, measure: Box<RamMeasure>) -> u64;
        /// Removes an account; waits for a measurement in flight. An unknown id is a no-op.
        fn ram_unregister_account(id: u64);
    }
}

impl ffi::RamUsage {
    /// RAM held by heaps: mimalloc plus the system allocator.
    pub fn heap_bytes(&self) -> u64 {
        self.mimalloc_bytes + self.system_heap_committed_bytes
    }

    /// RAM backing the registered thread stacks.
    pub fn stack_bytes(&self) -> u64 {
        self.stacks.iter().map(|stack| stack.committed_bytes).sum()
    }

    /// Stack plus heap: the figure the engine accounts for.
    pub fn tracked_bytes(&self) -> u64 {
        self.heap_bytes() + self.stack_bytes()
    }

    /// Resident memory that is neither heap nor a registered stack: code and library images, mapped files, driver memory, and the stacks of
    /// threads that never registered.
    pub fn other_bytes(&self) -> u64 {
        self.resident_bytes.saturating_sub(self.tracked_bytes())
    }

    /// Threads the OS reports that have no registered stack (their stacks are missing from [`stack_bytes`](Self::stack_bytes)).
    pub fn unregistered_threads(&self) -> u64 {
        self.os_thread_count.saturating_sub(self.stacks.len() as u64)
    }
}

use std::panic::{catch_unwind, AssertUnwindSafe};

/// Reports an error through the engine's log (console, log file and every registered sink) rather than printing to stderr. Errors are
/// flushed immediately so they survive an abort that follows.
///
/// The record carries the Rust call site (`file:line`, as rustc spells the path; the engine strips any project root it knows).
#[track_caller]
pub fn log_error(message: &str) {
    let at = std::panic::Location::caller();
    ffi::log_message_at(4, message, at.file(), at.line(), "");
}

/// Reports a warning through the engine's log; see [`log_error`].
#[track_caller]
pub fn log_warn(message: &str) {
    let at = std::panic::Location::caller();
    ffi::log_message_at(3, message, at.file(), at.line(), "");
}

/// A panic must never unwind into C++ frames (undefined behavior); report it and abort.
///
/// Mirrors `guard()` in `sturdy/src/runtime.rs`; duplicated here (this crate cannot reach that
/// private fn in the `sturdy` crate) for the two callbacks below, both of which can run on
/// arbitrary engine/worker threads, possibly concurrently.
///
/// `pub(crate)` rather than private: `schedule.rs`'s system trampolines need the exact same
/// abort-on-panic behavior (called from arbitrary scheduler worker threads, possibly
/// concurrently) and reuse this copy rather than triplicating it.
pub(crate) fn guard<R>(what: &str, f: impl FnOnce() -> R) -> R {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(value) => value,
        Err(payload) => {
            let reason = payload
                .downcast_ref::<&str>()
                .map(|s| (*s).to_owned())
                .or_else(|| payload.downcast_ref::<String>().cloned())
                .unwrap_or_else(|| "a non-string panic payload".to_owned());
            log_error(&format!("`{what}` callback panicked: {reason}; aborting (cannot unwind through C++)"));
            std::process::abort();
        }
    }
}

/// Holds the closure an account measures itself with. Runs on whichever thread takes a snapshot, so it must be `Send + Sync`; a panic inside
/// it aborts the process rather than unwinding into C++.
pub struct RamMeasure(pub Box<dyn Fn() -> u64 + Send + Sync>);

fn ram_measure_call(measure: &RamMeasure) -> u64 {
    guard("ram account", || (measure.0)())
}

/// See [`LogSink`].
pub type LogSinkFn = Box<dyn Fn(ffi::LogLevel, &str) + Send + Sync>;

/// Holds the boxed log-sink closure installed through [`ffi::log_add_sink`].
///
/// May be invoked from arbitrary engine/spdlog threads, possibly concurrently, so the closure must
/// be `Send + Sync`; a panic inside it aborts the process rather than unwinding into C++.
pub struct LogSink(pub LogSinkFn);

fn log_sink_call(sink: &LogSink, level: ffi::LogLevel, message: &[u8]) {
    // spdlog messages are almost always UTF-8, but nothing guarantees it; go through a lossy
    // conversion (same approach as `input_text_this_tick` in the root shim) instead of letting a
    // stray byte turn into an abort at the FFI boundary.
    let message = String::from_utf8_lossy(message);
    guard("log sink", || (sink.0)(level, &message));
}

/// Where a log message was logged from: the C++ call site, or the origin a binding reported. `file` is relative to the project with
/// forward slashes; it is empty (and `line` 0) when nobody said.
#[derive(Debug, Clone, Copy)]
pub struct LogLocation<'a> {
    pub file: &'a str,
    pub line: u32,
    /// The enclosing function as the compiler spells it; may be empty.
    pub function: &'a str,
    /// The thread that logged it: an opaque number, stable for the thread's life.
    pub thread_id: u64,
}

impl LogLocation<'_> {
    /// Whether a file was recorded.
    pub fn known(&self) -> bool {
        !self.file.is_empty()
    }
}

/// See [`LogRecordSink`].
pub type LogRecordSinkFn = Box<dyn Fn(ffi::LogLevel, &LogLocation<'_>, &str) + Send + Sync>;

/// Holds the boxed closure installed through [`ffi::log_add_record_sink`]: like [`LogSink`] but told where each message came from.
/// Same threading rules: `Send + Sync`, and a panic inside it aborts the process.
pub struct LogRecordSink(pub LogRecordSinkFn);

fn log_record_sink_call(
    sink: &LogRecordSink,
    level: ffi::LogLevel,
    message: &[u8],
    file: &[u8],
    line: u32,
    function: &[u8],
    thread_id: u64,
) {
    let message = String::from_utf8_lossy(message);
    let file = String::from_utf8_lossy(file);
    let function = String::from_utf8_lossy(function);
    let location = LogLocation { file: &file, line, function: &function, thread_id };
    guard("log record sink", || (sink.0)(level, &location, &message));
}

/// Holds the boxed one-shot closure consumed by [`ffi::scheduler_spawn`].
///
/// Runs once, on whichever worker thread the scheduler picks, so the closure must be `Send`; a
/// panic inside it aborts the process rather than unwinding into C++.
pub struct SchedulerTask(pub Option<Box<dyn FnOnce() + Send>>);

fn scheduler_task_run(task: &mut SchedulerTask) {
    if let Some(work) = task.0.take() {
        guard("scheduler task", work);
    }
}
