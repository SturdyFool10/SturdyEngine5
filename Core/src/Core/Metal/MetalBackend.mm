// The Metal EngineBackend: instance/device selection and per-window surfaces.
//
// EXPERIMENTAL. Written without access to Apple hardware or a macOS SDK: it has never been compiled or run. See plans/metal-backend.md.

#include <Core/Metal/MetalBackend.hpp>

#include <Foundation/Foundation.hpp>

#include <Core/GraphicsBackendError.hpp>
#include <Core/Metal/RHI/MetalAdapter.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <ranges>
#include <utility>

namespace SFT::Core::Metal {

    namespace {

        [[nodiscard]] GraphicsBackendErrorCode to_graphics_error_code(RHI::RhiErrorCode code) noexcept {
            switch (code) {
                case RHI::RhiErrorCode::Unsupported: return GraphicsBackendErrorCode::Unsupported;
                case RHI::RhiErrorCode::OutOfMemory: return GraphicsBackendErrorCode::OutOfMemory;
                case RHI::RhiErrorCode::DeviceLost: return GraphicsBackendErrorCode::DeviceLost;
                case RHI::RhiErrorCode::SurfaceLost: return GraphicsBackendErrorCode::SurfaceLost;
                case RHI::RhiErrorCode::FullScreenExclusiveLost: return GraphicsBackendErrorCode::FullScreenExclusiveLost;
                case RHI::RhiErrorCode::OperationFailed:
                case RHI::RhiErrorCode::NotReady:
                case RHI::RhiErrorCode::InvalidArgument: return GraphicsBackendErrorCode::OperationFailed;
            }
            return GraphicsBackendErrorCode::OperationFailed;
        }

    } // namespace

    MetalBackend::MetalBackend(ConstructorKey key) : EngineBackend(key) {}

    MetalBackend::~MetalBackend() { destroy_resources(); }

    RendererExpected<RenderSurfaceHandle> MetalBackend::initialize(const RendererCreateInfo &init) {
        if (initialized_) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Metal backend is already initialized.");
        }
        if (init.window == nullptr) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed,
                                          "Metal backend requires a window to create its primary surface.");
        }

        const RHI::InstanceDesc instance_desc{.application_name = init.app_name};
        const RHI::BackendRegistration registration = metal_backend_registration();
        auto instance = registration.create_instance(instance_desc);
        if (!instance) [[unlikely]] {
            return graphics_backend_error(to_graphics_error_code(instance.error().code),
                                          std::format("Failed to create the Metal instance: {}", instance.error().message));
        }
        auto adapters = (*instance)->enumerate_adapters();
        if (!adapters) [[unlikely]] {
            return graphics_backend_error(to_graphics_error_code(adapters.error().code),
                                          std::format("Failed to enumerate Metal devices: {}", adapters.error().message));
        }
        if (adapters->empty()) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "This Mac has no Metal device.");
        }

        // A caller pinning a GPU names it by the id the inventory printed; anything else (including another backend's id) falls back to the
        // first device, which the system orders with the one driving the display first.
        const auto matches_request = [&init](const std::unique_ptr<RHI::RhiAdapter> &candidate) {
            return candidate != nullptr && !init.physical_device_id.empty() &&
                   (candidate->info().physical_device_id == init.physical_device_id || candidate->info().name == init.physical_device_id);
        };
        auto selected = std::ranges::find_if(*adapters, matches_request);
        if (selected == adapters->end()) {
            selected = adapters->begin();
        }

        RHI::RhiAdapter &adapter = **selected;
        const RHI::DeviceRequest device_request{.required_features = init.features.required_rhi_features, .label = "Sturdy Metal device"};
        auto device = adapter.create_device(device_request);
        if (!device) [[unlikely]] {
            return graphics_backend_error(to_graphics_error_code(device.error().code),
                                          std::format("Failed to create the Metal device: {}", device.error().message));
        }

        instance_ = std::move(*instance);
        device_ = std::move(*device);
        adapter_info_ = adapter.info();
        initialized_ = true;

        capabilities_.multithreaded_command_recording = false;
        capabilities_.async_compute = false;
        capabilities_.raytracing = false;
        capabilities_.mesh_shaders = false;
        capabilities_.bindless = false;
        capabilities_.timeline_semaphores = true;
        const auto resolution = resolve_frames_in_flight(init.features.desired_frames_in_flight, 2, 3);
        capabilities_.max_frames_in_flight = resolution ? resolution->resolved : 2;

        Foundation::log_info("Metal backend initialized on {} [{}]", adapter_info_->name, adapter_info_->api_version);

        auto primary_surface = create_surface(*init.window);
        if (!primary_surface) [[unlikely]] {
            const GraphicsBackendError error = primary_surface.error();
            destroy_resources();
            return std::unexpected(error);
        }
        return primary_surface;
    }

    RendererExpected<RenderSurfaceHandle> MetalBackend::create_surface(WindowManager::Window &window) {
        if (!initialized_ || !device_) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Metal backend must be initialized before creating a surface.");
        }
        const auto native = window.native_window_handle();
        if (!native) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed,
                                          std::format("Failed to query the native window handle for a Metal surface: {}", native.error().message));
        }
        if (native->system != WindowManager::NativeWindowSystem::Cocoa || native->window == nullptr) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported, "Metal presents only to Cocoa windows.");
        }
        const WindowManager::WindowId window_id = window.id();
        if (surfaces_.contains(window_id)) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "A Metal surface already exists for this window.");
        }
        auto surface = device_->create_surface(RHI::SurfaceDesc{
            .system = RHI::WindowSystem::Cocoa,
            .display = native->display,
            .window = native->window,
            .label = "Sturdy Metal surface",
        });
        if (!surface) [[unlikely]] {
            return graphics_backend_error(to_graphics_error_code(surface.error().code),
                                          std::format("Failed to create the Metal surface: {}", surface.error().message));
        }
        surfaces_.emplace(window_id, *surface);
        Foundation::log_info("Metal surface created for window {}.", static_cast<usize>(window_id));
        return RenderSurfaceHandle{window_id};
    }

    RendererExpected<RenderSurfaceHandle> MetalBackend::create_window_surface(WindowManager::Window &window, u32) { return create_surface(window); }

    void MetalBackend::destroy_window_surface(RenderSurfaceHandle surface) noexcept {
        const auto it = surfaces_.find(surface.window_id);
        if (it == surfaces_.end()) {
            return;
        }
        if (device_) {
            device_->destroy_surface(it->second);
        }
        surfaces_.erase(it);
        Foundation::log_info("Metal surface destroyed for window {}.", static_cast<u64>(surface.window_id));
    }

    void MetalBackend::on_surface_resize_needed(RenderSurfaceHandle, Extent2D) noexcept {
        // The renderer answers a resize by recreating its swapchain through the RHI, which resizes the layer's drawable.
    }

    RendererCapabilities MetalBackend::capabilities() const noexcept { return capabilities_; }

    RHI::RenderThreadingCapabilities MetalBackend::render_threading_capabilities() const noexcept {
        // Conservative until it has been run: one dedicated render thread, no parallel recording (each encoder here is a separate command
        // buffer on one queue, which Metal would allow, but nothing has verified it), and presentation on the render thread.
        const RHI::RenderThreadingCapabilities capabilities{
            .backend_allows_dedicated_render_thread = true,
            .backend_allows_parallel_command_recording = false,
            .backend_allows_async_presentation = false,
            .platform_allows_threads = RHI::compile_time_rhi_multithreading_allowed,
            .requires_graphics_calls_on_owner_thread = false,
        };
        return RHI::RenderThreadingCapabilities{
            .backend_allows_dedicated_render_thread = capabilities.backend_allows_dedicated_render_thread,
            .backend_allows_parallel_command_recording = capabilities.backend_allows_parallel_command_recording,
            .backend_allows_async_presentation = capabilities.backend_allows_async_presentation,
            .platform_allows_threads = capabilities.platform_allows_threads,
            .requires_graphics_calls_on_owner_thread = capabilities.requires_graphics_calls_on_owner_thread,
            .recommended_mode = RHI::choose_render_threading_mode(capabilities),
        };
    }

    RHI::RhiDevice *MetalBackend::rhi_device() noexcept { return device_.get(); }

    const RHI::RhiDevice *MetalBackend::rhi_device() const noexcept { return device_.get(); }

    RendererExpected<RHI::SurfaceHandle> MetalBackend::rhi_surface_for(RenderSurfaceHandle surface) {
        const auto it = surfaces_.find(surface.window_id);
        if (it == surfaces_.end()) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::OperationFailed, "Cannot get an RHI surface for an unknown Metal surface.");
        }
        return it->second;
    }

    optional<GpuInfo> MetalBackend::gpu_info() const {
        if (!adapter_info_) {
            return std::nullopt;
        }
        return GpuInfo{
            .name = adapter_info_->name,
            .vendor = adapter_info_->vendor,
            .driver_version = adapter_info_->driver_version,
            .api_version = adapter_info_->api_version,
            .device_type = RHI::device_type_name(adapter_info_->device_type),
            .vendor_id = adapter_info_->vendor_id,
            .device_id = adapter_info_->device_id,
        };
    }

    void MetalBackend::wait_idle() noexcept {
        if (device_) {
            device_->wait_idle();
        }
    }

    void MetalBackend::destroy_resources() noexcept {
        wait_idle();
        if (device_) {
            for (const RHI::SurfaceHandle surface : surfaces_ | std::views::values) {
                device_->destroy_surface(surface);
            }
        }
        surfaces_.clear();
        device_.reset();
        instance_.reset();
        adapter_info_.reset();
        initialized_ = false;
    }

} // namespace SFT::Core::Metal

namespace SFT::Core {

    unique_ptr<EngineBackend> create_metal_backend() { return EngineBackend::create_erased<Metal::MetalBackend>(); }

} // namespace SFT::Core
