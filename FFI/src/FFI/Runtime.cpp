/// C ABI implementation of the application-hosting seam: configuration, the `Engine::GameLogic`
/// bridge that forwards virtual calls to caller-supplied function pointers, and the blocking
/// `sturdy_runtime_run` entry point.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Core/BackendInventory.hpp>
#include <Engine/CompositeGameLogic.hpp>
#include <Runtime/Runtime.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;
    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::set_error;

    /// Forwards `Engine::GameLogic`'s virtual calls to the caller's function pointers.
    ///
    /// Owns the responsibility for invoking `destroy` on `user_data` exactly once: whichever path
    /// tears this object down — normal shutdown, a failed startup, an exception unwinding out of
    /// the frame loop — runs the destructor, so a binding's language-side object is released at a
    /// defined point rather than leaking.
    class ForeignGameLogic final : public SFT::Engine::GameLogic {
      public:
        /// Constructs a `ForeignGameLogic` from the supplied callback table.
        ///
        /// @param interface_table Caller-supplied callbacks, copied by value. The caller's own
        ///        struct need not outlive this object.
        /// @param failure_flag Set when a callback reports failure, so `sturdy_runtime_run` can
        ///        distinguish "your callback said no" from "the engine failed on its own".
        ///
        /// @note This function does not throw exceptions.
        ForeignGameLogic(const SturdyGameLogic &interface_table,
                         std::atomic<bool> &failure_flag,
                         std::atomic<bool> &initialized_flag) noexcept
            : interface_(interface_table), failure_flag_(failure_flag), initialized_flag_(initialized_flag) {}

        /// Destroys the `ForeignGameLogic` and releases the caller's user data.
        ///
        /// @note This function does not throw exceptions.
        ~ForeignGameLogic() override {
            if (interface_.destroy != nullptr) {
                interface_.destroy(interface_.user_data);
            }
        }

        /// Handles the engine initialized event by forwarding to the caller.
        ///
        /// @param engine Engine to expose for the duration of the callback.
        ///
        /// @return Returns success, or an error when the caller's callback reported failure.
        /// @note Normal failures are returned through the type-specific error/status state.
        [[nodiscard]] SFT::Engine::GameLogicResult on_engine_initialized(SFT::Engine::Engine &engine) override {
            // Recorded before the null check: reaching this point at all means the engine came up,
            // which is the fact sturdy_runtime_run needs, whether or not the caller wanted a hook.
            initialized_flag_.store(true, std::memory_order_relaxed);

            if (interface_.on_engine_initialized == nullptr) {
                return {};
            }

            const ScopedHandle engine_handle{HandleKind::Engine, &engine};
            const SturdyBool accepted = interface_.on_engine_initialized(
                SturdyEngine{engine_handle.token()}, interface_.user_data);
            if (accepted == STURDY_FALSE) {
                failure_flag_.store(true, std::memory_order_relaxed);
                std::string reason = "the C ABI on_engine_initialized callback reported failure";
                if (std::string detail = SFT::Ffi::take_callback_failure_detail(); !detail.empty()) reason += ": " + detail;
                return std::unexpected(SFT::Engine::GameLogicError{SFT::UString{reason}});
            }
            return {};
        }

        /// Requests render frame parameters from the caller.
        ///
        /// @param engine Engine to expose for the duration of the callback.
        /// @param surface Surface the frame is being produced for.
        /// @param frame Timing and geometry for this frame.
        ///
        /// @return The configured parameters, or `std::nullopt` when the caller declined to render.
        /// @note Concrete implementations define backend-specific failure details.
        [[nodiscard]] std::optional<SFT::Engine::RenderFrameParameters> request_render_frame(
            SFT::Engine::Engine &engine,
            SFT::Core::RenderSurfaceHandle surface,
            const SFT::Core::FrameInput &frame) override {
            if (interface_.request_render_frame == nullptr) {
                return std::nullopt;
            }

            SFT::Engine::RenderFrameParameters parameters{};
            // Start from the standard pipeline rather than a default-constructed (empty) graph, so
            // a caller that only positions a camera still gets a complete, sensible frame. An
            // empty graph would present nothing, which reads as a broken binding rather than as
            // the deliberate choice it would be in C++.
            parameters.render_graph = SFT::Engine::RenderGraph::standard();
            // Pre-match the camera to the surface so the aspect ratio is correct without the
            // caller having to notice. Overridable via sturdy_frame_set_camera_viewport.
            if (frame.framebuffer_width != 0 && frame.framebuffer_height != 0) {
                parameters.camera.set_viewport_size(frame.framebuffer_width, frame.framebuffer_height);
            }

            SturdyFrameInput input{};
            input.struct_size = static_cast<uint32_t>(sizeof(SturdyFrameInput));
            input.delta_seconds = frame.delta_seconds;
            input.frame_index = frame.frame_index;
            input.framebuffer_width = frame.framebuffer_width;
            input.framebuffer_height = frame.framebuffer_height;
            input.live_resize = frame.live_resize ? STURDY_TRUE : STURDY_FALSE;

            const ScopedHandle engine_handle{HandleKind::Engine, &engine};
            const ScopedHandle frame_handle{HandleKind::Frame, &parameters};
            const SturdyBool render = interface_.request_render_frame(
                SturdyEngine{engine_handle.token()},
                SturdySurface{static_cast<uint64_t>(surface.window_id)},
                &input,
                SturdyFrame{frame_handle.token()},
                interface_.user_data);

            if (render == STURDY_FALSE) {
                return std::nullopt;
            }
            return parameters;
        }

        /// Handles the shutdown event by forwarding to the caller.
        ///
        /// @param engine Engine to expose for the duration of the callback.
        ///
        /// @note This function does not throw exceptions.
        void on_shutdown(SFT::Engine::Engine &engine) noexcept override {
            if (interface_.on_shutdown != nullptr) {
                const ScopedHandle engine_handle{HandleKind::Engine, &engine};
                interface_.on_shutdown(SturdyEngine{engine_handle.token()}, interface_.user_data);
            }
        }

      private:
        SturdyGameLogic interface_;
        std::atomic<bool> &failure_flag_;
        std::atomic<bool> &initialized_flag_;
    };

    /// Wraps the application's game logic (one module, or a `CompositeGameLogic` of several) to drop the on-screen UI this ABI
    /// created once, after every module has shut down, since modules may share it.
    class UiReleasingGameLogic final : public SFT::Engine::GameLogic {
      public:
        explicit UiReleasingGameLogic(std::unique_ptr<SFT::Engine::GameLogic> inner) noexcept : inner_(std::move(inner)) {}

        [[nodiscard]] SFT::Engine::GameLogicResult on_engine_initialized(SFT::Engine::Engine &engine) override {
            return inner_->on_engine_initialized(engine);
        }

        [[nodiscard]] std::optional<SFT::Engine::RenderFrameParameters> request_render_frame(
            SFT::Engine::Engine &engine,
            SFT::Core::RenderSurfaceHandle surface,
            const SFT::Core::FrameInput &frame) override {
            return inner_->request_render_frame(engine, surface, frame);
        }

        void on_shutdown(SFT::Engine::Engine &engine) noexcept override {
            inner_->on_shutdown(engine);
            SFT::Ffi::release_ui_state();
        }

      private:
        std::unique_ptr<SFT::Engine::GameLogic> inner_;
    };

    /// State of the one runtime this process may run, shared with the game-logic objects it creates.
    ///
    /// Those objects can outlive the entry point's stack frame on Web (the main loop is asynchronous), so the flags live here
    /// rather than on the stack. That is only sound because `g_runtime_active` below admits exactly one runtime at a time.
    struct ActiveRuntime {
        std::atomic<bool> callback_failed{false};
        // Whether the engine got far enough to hand game logic a live engine. Distinguishes "the
        // device or window could not be created" from "the application ran and chose to exit
        // nonzero", which Runtime::run collapses into a single exit code.
        std::atomic<bool> engine_initialized{false};
    };

    ActiveRuntime g_active;

    /// Whether a runtime is currently executing in this process.
    ///
    /// Guards both `g_active` and the engine's own process-wide state (window manager, graphics
    /// device), neither of which supports two concurrent applications.
    std::atomic<bool> g_runtime_active{false};

    /// Releases the runtime claim taken by `sturdy_runtime_run`.
    ///
    /// The caller's `destroy` hooks are not run here: the game-logic objects that own them are destroyed on every path (they
    /// are built right after the claim and owned by `Runtime::run_logic`), so a failed startup cannot leak user data either.
    ///
    /// @note This function does not throw exceptions.
    void release_runtime() noexcept {
        g_active.callback_failed.store(false, std::memory_order_relaxed);
        g_active.engine_initialized.store(false, std::memory_order_relaxed);
        g_runtime_active.store(false, std::memory_order_release);
    }

    /// Releases the runtime claim when its scope ends, on every path including an exception
    /// unwinding out of `Runtime::run`.
    class RuntimeClaim {
      public:
        /// Constructs a `RuntimeClaim`.
        ///
        /// @note This function does not throw exceptions.
        RuntimeClaim() noexcept = default;

        /// Destroys the `RuntimeClaim` and releases the runtime.
        ///
        /// @note This function does not throw exceptions.
        ~RuntimeClaim() { release_runtime(); }

        /// Disables this construction form for `RuntimeClaim`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        RuntimeClaim(const RuntimeClaim &) = delete;
        /// Assigns a new value to this `RuntimeClaim`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        RuntimeClaim &operator=(const RuntimeClaim &) = delete;
    };

    /// Resolves the requested backend into the engine's backend and window-surface enumerations.
    ///
    /// @param backend Value received from the caller.
    /// @param out_backend Receives the RHI backend.
    /// @param out_graphics_api Receives the matching window graphics API, which must agree with
    ///        the backend or the window will be created with the wrong native surface type.
    ///
    /// @return Returns `true` when `backend` is available on this platform; otherwise `false`.
    /// @note This function does not throw exceptions.
    [[nodiscard]] bool resolve_backend(SturdyBackend backend,
                                       SFT::RHI::BackendType *out_backend,
                                       SFT::WindowManager::WindowGraphicsApi *out_graphics_api) noexcept {
        SturdyBackend selected = backend;
        if (selected == STURDY_BACKEND_DEFAULT) {
#if defined(_WIN32)
            selected = STURDY_BACKEND_D3D12;
#else
            selected = STURDY_BACKEND_VULKAN;
#endif
        }

        switch (selected) {
        case STURDY_BACKEND_VULKAN:
            *out_backend = SFT::RHI::BackendType::Vulkan;
            *out_graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
            return true;
        case STURDY_BACKEND_D3D12:
#if defined(_WIN32)
            *out_backend = SFT::RHI::BackendType::D3D12;
            *out_graphics_api = SFT::WindowManager::WindowGraphicsApi::Direct3D;
            return true;
#else
            // D3D12 sources are excluded from non-Windows builds entirely, so this is not a
            // runtime capability question — the backend does not exist in this binary.
            return false;
#endif
        case STURDY_BACKEND_WEBGPU:
#if defined(STURDY_ENABLE_WEBGPU)
            *out_backend = SFT::RHI::BackendType::WebGpu;
            *out_graphics_api = SFT::WindowManager::WindowGraphicsApi::WebGPU;
            return true;
#else
            // WebGPU sources are excluded from this build entirely (STURDY_ENABLE_WEBGPU was not
            // set and the target is not Web, which forces it on unconditionally) -- not a runtime
            // capability question, the backend does not exist in this binary.
            return false;
#endif
        case STURDY_BACKEND_METAL:
            // Core/Metal does not exist as a package at all yet (see
            // [[project_webgpu_backend]]'s completeness audit) -- macOS is still fully served via
            // Vulkan-over-MoltenVK or STURDY_BACKEND_WEBGPU (Dawn-over-Metal), so this is a real,
            // named "not yet" rather than a silent gap.
            return false;
        case STURDY_BACKEND_DEFAULT:
        case STURDY_BACKEND_FORCE_U32:
        default:
            return false;
        }
    }

    /// Translates an ABI vsync mode to the engine's own enumeration.
    ///
    /// @param vsync Value received from the caller.
    /// @param out_mode Receives the translated value.
    ///
    /// @return Returns `true` when `vsync` is a value this build recognizes; otherwise `false`.
    /// @note This function does not throw exceptions.
    [[nodiscard]] bool translate_vsync(SturdyVSync vsync, SFT::Core::VSyncMode *out_mode) noexcept {
        switch (vsync) {
        case STURDY_VSYNC_OFF:
            *out_mode = SFT::Core::VSyncMode::Off;
            return true;
        case STURDY_VSYNC_ON:
            *out_mode = SFT::Core::VSyncMode::On;
            return true;
        case STURDY_VSYNC_ADAPTIVE:
            *out_mode = SFT::Core::VSyncMode::Adaptive;
            return true;
        case STURDY_VSYNC_FORCE_U32:
        default:
            return false;
        }
    }

    /// Copies `source` into a fixed-size buffer, always null-terminating and truncating rather
    /// than overflowing if it does not fit.
    ///
    /// @param source Text to copy.
    /// @param dest Destination buffer.
    /// @param dest_size Size of `dest`, in bytes. A size of 0 writes nothing.
    ///
    /// @note This function does not throw exceptions.
    void copy_fixed_string(std::string_view source, char *dest, size_t dest_size) noexcept {
        if (dest_size == 0) {
            return;
        }
        const size_t to_copy = std::min(source.size(), dest_size - 1);
        std::memcpy(dest, source.data(), to_copy);
        dest[to_copy] = '\0';
    }

    /// Translates the engine's device type to the ABI's.
    ///
    /// @param type Engine-side value.
    ///
    /// @return Returns the ABI spelling; unrecognized values map to `STURDY_DEVICE_TYPE_OTHER`
    ///         rather than failing, since this is descriptive metadata, not a value the caller acts
    ///         on the way it would an unrecognized request.
    /// @note This function does not throw exceptions.
    [[nodiscard]] SturdyDeviceType translate_device_type(SFT::RHI::DeviceType type) noexcept {
        switch (type) {
        case SFT::RHI::DeviceType::IntegratedGpu:
            return STURDY_DEVICE_TYPE_INTEGRATED_GPU;
        case SFT::RHI::DeviceType::DiscreteGpu:
            return STURDY_DEVICE_TYPE_DISCRETE_GPU;
        case SFT::RHI::DeviceType::VirtualGpu:
            return STURDY_DEVICE_TYPE_VIRTUAL_GPU;
        case SFT::RHI::DeviceType::Software:
            return STURDY_DEVICE_TYPE_SOFTWARE;
        case SFT::RHI::DeviceType::Emulated:
            return STURDY_DEVICE_TYPE_EMULATED;
        case SFT::RHI::DeviceType::Other:
        default:
            return STURDY_DEVICE_TYPE_OTHER;
        }
    }

    /// Computes which ABI-spelled backends a physical GPU's per-backend support entries cover.
    ///
    /// @param api_support Per-backend capability entries from a `PhysicalGpu`.
    ///
    /// @return Returns the bitmask of `SturdyBackendMask` values.
    /// @note This function does not throw exceptions.
    [[nodiscard]] uint32_t backend_mask_for(const std::vector<SFT::RHI::GpuApiSupport> &api_support) noexcept {
        uint32_t mask = 0;
        for (const SFT::RHI::GpuApiSupport &support : api_support) {
            switch (support.adapter.backend) {
                case SFT::RHI::BackendType::Vulkan: mask |= STURDY_BACKEND_MASK_VULKAN; break;
                case SFT::RHI::BackendType::D3D12: mask |= STURDY_BACKEND_MASK_D3D12; break;
                case SFT::RHI::BackendType::Metal: mask |= STURDY_BACKEND_MASK_METAL; break;
                case SFT::RHI::BackendType::WebGpu: mask |= STURDY_BACKEND_MASK_WEBGPU; break;
                default: break;
            }
        }
        return mask;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_runtime_config_init(SturdyRuntimeConfig *config) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "config must not be null");
        }

        *config = SturdyRuntimeConfig{};
        config->struct_size = static_cast<uint32_t>(sizeof(SturdyRuntimeConfig));
        config->window_width = 1280;
        config->window_height = 720;
        config->window_resizable = STURDY_TRUE;
        config->graphics_backend = STURDY_BACKEND_DEFAULT;
        config->vsync = STURDY_VSYNC_ON;
        config->enable_raytracing = STURDY_FALSE;
        config->enable_shader_disk_cache = STURDY_TRUE;
        // Off by default: publishing raw backend objects is an explicit opt-in, not something a
        // caller should acquire by forgetting to set a field.
        config->enable_native_access = STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_gpu_enumerate(SturdyGpuInfo *out_gpus,
                                                  uint32_t capacity,
                                                  uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output count pointer must not be null");
        }
        if (out_gpus == nullptr && capacity != 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT,
                             "output buffer must not be null when capacity is nonzero");
        }

        SFT::RHI::InstanceDesc instance_desc{};
        instance_desc.application_name = "Sturdy FFI GPU enumeration";
        const SFT::RHI::GpuInventory inventory = SFT::Core::enumerate_gpu_inventory(instance_desc);

        *out_count = static_cast<uint32_t>(inventory.gpus.size());
        const uint32_t to_copy = std::min<uint32_t>(capacity, *out_count);
        for (uint32_t i = 0; i < to_copy; ++i) {
            const SFT::RHI::PhysicalGpu &gpu = inventory.gpus[i];
            SturdyGpuInfo &info = out_gpus[i];
            info = SturdyGpuInfo{};
            info.struct_size = static_cast<uint32_t>(sizeof(SturdyGpuInfo));
            copy_fixed_string(gpu.name, info.name, sizeof(info.name));
            copy_fixed_string(gpu.vendor, info.vendor, sizeof(info.vendor));
            copy_fixed_string(gpu.physical_device_id, info.physical_device_id, sizeof(info.physical_device_id));
            info.device_type = translate_device_type(gpu.device_type);
            info.vendor_id = gpu.vendor_id;
            info.device_id = gpu.device_id;
            info.supported_backends = backend_mask_for(gpu.api_support);
        }
        return STURDY_OK;
    });
}

} // extern "C"

namespace {

    /// Everything `sturdy_runtime_run` and `sturdy_runtime_run_modules` share: validates the configuration, claims the process's
    /// one runtime, builds the engine configuration, runs, and reports how it ended.
    ///
    /// @param make_logic Builds the game logic; called after the arguments are validated and the runtime is claimed, and from
    ///        then on the returned object owns the caller's `user_data` (its destructor runs each `destroy` hook), so callers
    ///        that fail validation keep ownership and callers that get this far never leak it.
    SturdyResult run_runtime(const SturdyRuntimeConfig *config,
                             int32_t argc,
                             const char *const *argv,
                             int32_t *out_exit_code,
                             const std::function<std::unique_ptr<SFT::Engine::GameLogic>()> &make_logic) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "config must not be null");
        }
        // Layout history: v0.1 is the only layout of either struct, so these are equality checks
        // today. When fields are appended they become range checks against the oldest supported
        // layout, with the unsupplied tail left at its default — that is the whole story for how
        // an older binding keeps working against a newer engine.
        if (config->struct_size != sizeof(SturdyRuntimeConfig)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE,
                             "SturdyRuntimeConfig size does not match this engine build");
        }
        if (argc < 0 || (argc > 0 && argv == nullptr)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT,
                             "argv must not be null when argc is greater than zero");
        }
        if (config->window_width == 0 || config->window_height == 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "window dimensions must be nonzero");
        }

        SFT::RHI::BackendType backend{};
        SFT::WindowManager::WindowGraphicsApi graphics_api{};
        if (!resolve_backend(config->graphics_backend, &backend, &graphics_api)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT,
                             "the requested graphics backend is not available on this platform");
        }

        SFT::Core::VSyncMode vsync{};
        if (!translate_vsync(config->vsync, &vsync)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unrecognized vsync mode");
        }

        // Claim the process-wide runtime slot before touching g_active. acquire/release rather
        // than relaxed so a second thread that loses this race also sees the winner's writes.
        bool expected = false;
        if (!g_runtime_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return set_error(STURDY_ERROR_ALREADY_RUNNING,
                             "a Sturdy runtime is already running in this process");
        }

        g_active.callback_failed.store(false, std::memory_order_relaxed);
        g_active.engine_initialized.store(false, std::memory_order_relaxed);
        const RuntimeClaim claim;
        std::unique_ptr<SFT::Engine::GameLogic> logic = make_logic();

        SFT::Foundation::CliArgs args;
        args.reserve(static_cast<std::size_t>(argc));
        for (int32_t index = 0; index < argc; ++index) {
            args.emplace_back(argv[index] != nullptr ? argv[index] : "");
        }

        // ApplicationConfig borrows its string fields as `const char *`, so these owning copies
        // must outlive the Runtime::run() call below. The caller's own pointers are only
        // guaranteed for the duration of this function, which is not the same lifetime.
        const std::string app_name{config->app_name != nullptr ? config->app_name : "Sturdy Engine 5"};
        const std::string window_title{config->window_title != nullptr ? config->window_title
                                                                       : "Sturdy Engine 5"};
        const std::string shaders_directory{
            config->shaders_directory != nullptr ? config->shaders_directory : "Shaders"};
        const std::string physical_device_id{
            config->physical_device_id != nullptr ? config->physical_device_id : ""};

        SFT::Runtime::RuntimeConfig runtime_config{};
        runtime_config.application.primary_window.title = window_title.c_str();
        runtime_config.application.primary_window.extent = {config->window_width, config->window_height};
        runtime_config.application.primary_window.resizable = config->window_resizable != STURDY_FALSE;
        runtime_config.application.primary_window.graphics_api = graphics_api;
        runtime_config.application.engine.graphics_backend = backend;
        runtime_config.application.engine.graphics_physical_device_id = physical_device_id;
        runtime_config.application.engine.app_name = app_name.c_str();
        runtime_config.application.engine.shaders_directory = shaders_directory;
        runtime_config.application.engine.enable_shader_disk_cache =
            config->enable_shader_disk_cache != STURDY_FALSE;
        runtime_config.application.engine.features.raytracing = config->enable_raytracing != STURDY_FALSE;
        runtime_config.application.engine.features.enable_native_access_extension =
            config->enable_native_access != STURDY_FALSE;
        runtime_config.application.engine.features.presentation.vsync = vsync;
        runtime_config.primary_window_title = SFT::UString{window_title.c_str()};

        const SFT::i32 exit_code =
            SFT::Runtime::run_logic(args, std::move(runtime_config), std::move(logic));

        if (out_exit_code != nullptr) {
            *out_exit_code = exit_code;
        }

        // A callback that declined startup is reported as such, rather than as a generic nonzero
        // exit code, so a binding can tell its own rejection apart from an engine failure.
        if (g_active.callback_failed.load(std::memory_order_relaxed)) {
            return set_error(STURDY_ERROR_CALLBACK_FAILED,
                             "a game logic callback reported failure");
        }
        // Nonzero exit without the engine ever reaching game logic means startup itself failed —
        // no window, no device, or a requested GPU that this machine does not have. Reporting that
        // as STURDY_OK would leave a caller inspecting an exit code with no idea what went wrong.
        if (exit_code != 0 && !g_active.engine_initialized.load(std::memory_order_relaxed)) {
            return set_error(STURDY_ERROR_INITIALIZATION_FAILED,
                             "the engine failed to initialize; see the engine log for the cause");
        }
        return STURDY_OK;
    });
    }

    /// Builds one module's game logic from the caller's table, wired to the run's shared failure flags.
    [[nodiscard]] std::unique_ptr<SFT::Engine::GameLogic> make_foreign_logic(const SturdyGameLogic &table) {
        return std::make_unique<ForeignGameLogic>(table, g_active.callback_failed, g_active.engine_initialized);
    }

    // ---- live module changes ----

    /// A module loaded or reloaded into a running game reports failure through `sturdy_module_take_failure`, not through the flags
    /// that make `sturdy_runtime_run` return `STURDY_ERROR_CALLBACK_FAILED`, so it gets flags of its own.
    std::atomic<bool> g_live_callback_failed{false};
    std::atomic<bool> g_live_engine_initialized{false};

    [[nodiscard]] std::unique_ptr<SFT::Engine::GameLogic> make_live_foreign_logic(const SturdyGameLogic &table) {
        return std::make_unique<ForeignGameLogic>(table, g_live_callback_failed, g_live_engine_initialized);
    }

    std::mutex g_module_failures_mutex;
    std::map<const SFT::Engine::Engine *, std::vector<std::string>> g_module_failures;

    /// Remembers a failed live change for `sturdy_module_take_failure`.
    [[nodiscard]] std::function<void(SFT::Engine::GameLogicResult)> record_module_failure(SFT::Engine::Engine &engine) {
        return [engine = &engine](SFT::Engine::GameLogicResult result) {
            if (result) {
                return;
            }
            std::string message{std::string_view{result.error().message}};
            const std::lock_guard<std::mutex> lock{g_module_failures_mutex};
            g_module_failures[engine].push_back(std::move(message));
        };
    }

    /// The composite running on the engine, or sets the error and returns null.
    [[nodiscard]] SFT::Engine::CompositeGameLogic *running_composite(SturdyEngine engine, SFT::Engine::Engine **out_engine, SturdyResult *out_result) {
        SFT::Engine::Engine *resolved_engine = nullptr;
        if (const SturdyResult resolved = resolve_engine(engine, &resolved_engine); resolved != STURDY_OK) {
            *out_result = resolved;
            return nullptr;
        }
        SFT::Engine::CompositeGameLogic *composite = SFT::Engine::CompositeGameLogic::of(*resolved_engine);
        if (composite == nullptr) {
            *out_result = set_error(STURDY_ERROR_NOT_AVAILABLE, "no game is running on this engine; live module changes need sturdy_runtime_run_modules");
            return nullptr;
        }
        *out_engine = resolved_engine;
        return composite;
    }

} // namespace

namespace SFT::Ffi {
    std::function<void(SFT::Engine::GameLogicResult)> module_failure_recorder(SFT::Engine::Engine &engine) { return record_module_failure(engine); }
} // namespace SFT::Ffi

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_runtime_run(const SturdyRuntimeConfig *config,
                                                const SturdyGameLogic *game_logic,
                                                int32_t argc,
                                                const char *const *argv,
                                                int32_t *out_exit_code) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr || game_logic == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT,
                             "config and game_logic must not be null");
        }
        // Layout history: see run_runtime. The logic table is validated here, before the runtime is claimed, so a caller
        // that passes a bad struct keeps ownership of its user_data.
        if (game_logic->struct_size != sizeof(SturdyGameLogic)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE,
                             "SturdyGameLogic size does not match this engine build");
        }
        const SturdyGameLogic table = *game_logic;
        return run_runtime(config, argc, argv, out_exit_code, [&]() -> std::unique_ptr<SFT::Engine::GameLogic> {
            return std::make_unique<UiReleasingGameLogic>(make_foreign_logic(table));
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_runtime_run_modules(const SturdyRuntimeConfig *config,
                                                        const SturdyGameModule *modules,
                                                        uint32_t module_count,
                                                        int32_t argc,
                                                        const char *const *argv,
                                                        int32_t *out_exit_code) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr || (module_count != 0 && modules == nullptr)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "config and modules must not be null");
        }
        if (module_count == 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "at least one game module is required");
        }

        // Everything about the module list that can be checked without starting the engine is checked now, so the caller keeps
        // ownership of every user_data on failure. (Unknown dependencies and cycles are found when the modules start.)
        std::vector<std::string> names;
        names.reserve(module_count);
        for (uint32_t i = 0; i < module_count; ++i) {
            const SturdyGameModule &module = modules[i];
            if (module.struct_size != sizeof(SturdyGameModule)) {
                return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyGameModule size does not match this engine build");
            }
            if (module.logic.struct_size != sizeof(SturdyGameLogic)) {
                return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyGameLogic size does not match this engine build");
            }
            if (module.name == nullptr || module.name[0] == '\0') {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "every game module needs a non-empty name");
            }
            if (module.after_count != 0 && module.after == nullptr) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "after must not be null when after_count is nonzero");
            }
            for (uint32_t d = 0; d < module.after_count; ++d) {
                if (module.after[d] == nullptr) {
                    return set_error(STURDY_ERROR_INVALID_ARGUMENT, "after entries must not be null");
                }
                if (std::string_view{module.after[d]} == module.name) {
                    return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a game module cannot start after itself");
                }
            }
            if (std::find(names.begin(), names.end(), std::string{module.name}) != names.end()) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "two game modules share a name");
            }
            names.emplace_back(module.name);
        }

        // Copied: the caller's array and strings need only outlive this call's validation, not the run.
        struct Pending {
            std::string name;
            std::vector<std::string> after;
            bool contributes_scene;
            SturdyGameLogic table;
        };
        std::vector<Pending> pending;
        pending.reserve(module_count);
        for (uint32_t i = 0; i < module_count; ++i) {
            Pending entry{modules[i].name, {}, modules[i].contributes_scene != STURDY_FALSE, modules[i].logic};
            for (uint32_t d = 0; d < modules[i].after_count; ++d) {
                entry.after.emplace_back(modules[i].after[d]);
            }
            pending.push_back(std::move(entry));
        }

        return run_runtime(config, argc, argv, out_exit_code, [&]() -> std::unique_ptr<SFT::Engine::GameLogic> {
            // Every module's logic is built before any is added, so a rejected add still destroys the ones not yet added.
            std::vector<std::unique_ptr<SFT::Engine::GameLogic>> built;
            built.reserve(pending.size());
            for (const Pending &entry : pending) {
                built.push_back(make_foreign_logic(entry.table));
            }
            auto composite = std::make_unique<SFT::Engine::CompositeGameLogic>();
            for (std::size_t i = 0; i < pending.size(); ++i) {
                SFT::Engine::GameModuleOptions options{.after = pending[i].after, .contributes_scene = pending[i].contributes_scene};
                if (!composite->add(pending[i].name, std::move(built[i]), std::move(options))) {
                    return nullptr;
                }
            }
            return std::make_unique<UiReleasingGameLogic>(std::move(composite));
        });
    });
}

SturdyResult STURDY_ABI_CALL sturdy_module_request_unload(SturdyEngine engine, const char *name) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || name[0] == '\0') {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be empty");
        }
        SFT::Engine::Engine *resolved_engine = nullptr;
        SturdyResult failure = STURDY_OK;
        SFT::Engine::CompositeGameLogic *composite = running_composite(engine, &resolved_engine, &failure);
        if (composite == nullptr) {
            return failure;
        }
        composite->request_unload(*resolved_engine, name, record_module_failure(*resolved_engine));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_module_request_reload(SturdyEngine engine, const char *name, const SturdyGameLogic *logic) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || name[0] == '\0' || logic == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and logic must not be null or empty");
        }
        if (logic->struct_size != sizeof(SturdyGameLogic)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyGameLogic size does not match this engine build");
        }
        SFT::Engine::Engine *resolved_engine = nullptr;
        SturdyResult failure = STURDY_OK;
        SFT::Engine::CompositeGameLogic *composite = running_composite(engine, &resolved_engine, &failure);
        if (composite == nullptr) {
            return failure; // the caller keeps ownership of `logic`'s user_data: nothing was taken
        }
        composite->request_reload(*resolved_engine, name, make_live_foreign_logic(*logic), record_module_failure(*resolved_engine));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_module_request_load(SturdyEngine engine, const SturdyGameModule *module) {
    return guarded([&]() -> SturdyResult {
        if (module == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "module must not be null");
        }
        if (module->struct_size != sizeof(SturdyGameModule) || module->logic.struct_size != sizeof(SturdyGameLogic)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyGameModule or SturdyGameLogic size does not match this engine build");
        }
        if (module->name == nullptr || module->name[0] == '\0') {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the module needs a non-empty name");
        }
        if (module->after_count != 0 && module->after == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "after must not be null when after_count is nonzero");
        }
        SFT::Engine::GameModuleOptions options;
        options.contributes_scene = module->contributes_scene != STURDY_FALSE;
        for (uint32_t i = 0; i < module->after_count; ++i) {
            if (module->after[i] == nullptr) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "after entries must not be null");
            }
            options.after.emplace_back(module->after[i]);
        }
        SFT::Engine::Engine *resolved_engine = nullptr;
        SturdyResult failure = STURDY_OK;
        SFT::Engine::CompositeGameLogic *composite = running_composite(engine, &resolved_engine, &failure);
        if (composite == nullptr) {
            return failure;
        }
        composite->request_load(*resolved_engine, module->name, make_live_foreign_logic(module->logic), std::move(options),
                                record_module_failure(*resolved_engine));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_module_count(SturdyEngine engine, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        SFT::Engine::Engine *resolved_engine = nullptr;
        SturdyResult failure = STURDY_OK;
        SFT::Engine::CompositeGameLogic *composite = running_composite(engine, &resolved_engine, &failure);
        if (composite == nullptr) {
            return failure;
        }
        *out_count = static_cast<uint32_t>(composite->module_count());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_module_name(SturdyEngine engine, uint32_t index, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::Engine *resolved_engine = nullptr;
        SturdyResult failure = STURDY_OK;
        SFT::Engine::CompositeGameLogic *composite = running_composite(engine, &resolved_engine, &failure);
        if (composite == nullptr) {
            return failure;
        }
        const std::vector<std::string> names = composite->start_order();
        if (index >= names.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "module index is out of range");
        }
        return SFT::Ffi::copy_string_out(names[index], buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_module_take_failure(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::Engine *resolved_engine = nullptr;
        if (const SturdyResult resolved = resolve_engine(engine, &resolved_engine); resolved != STURDY_OK) {
            return resolved;
        }
        std::string message;
        {
            const std::lock_guard<std::mutex> lock{g_module_failures_mutex};
            const auto found = g_module_failures.find(resolved_engine);
            if (found == g_module_failures.end() || found->second.empty()) {
                return set_error(STURDY_ERROR_NOT_AVAILABLE, "no live module change has failed");
            }
            message = found->second.front();
        }
        // Removed only once it has been copied out, so a buffer that is too small can be retried with a larger one.
        const SturdyResult copied = SFT::Ffi::copy_string_out(message, buffer, capacity, out_length);
        if (copied == STURDY_OK) {
            const std::lock_guard<std::mutex> lock{g_module_failures_mutex};
            auto &queue = g_module_failures[resolved_engine];
            if (!queue.empty()) {
                queue.erase(queue.begin());
            }
        }
        return copied;
    });
}

} // extern "C"
