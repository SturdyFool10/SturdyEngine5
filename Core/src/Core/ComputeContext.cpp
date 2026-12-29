#include <Core/ComputeContext.hpp>

#include <format>
#include <utility>

namespace SFT::Core {

    ComputeContext::~ComputeContext() {
        if (backend_) {
            // everything queued on the device is let finish before the device goes
            backend_->wait_idle();
        }
    }

    RendererExpected<std::unique_ptr<ComputeContext>> ComputeContext::create(RHI::BackendType backend, std::string physical_device_id) {
        if (backend != RHI::BackendType::Vulkan) {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                          "A device for compute without a window is only available through Vulkan so far.");
        }
        auto engine_backend = create_engine_backend(backend);
        if (!engine_backend) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported, "This build has no such graphics backend.");
        }
        RendererCreateInfo info{};
        info.backend = backend;
        info.physical_device_id = std::move(physical_device_id);
        info.app_name = "Sturdy compute";
        info.headless = true;
        // a compute device compiles no shaders of the engine's and has no use of the shader cache's disk files
        info.enable_shader_disk_cache = false;
        if (auto result = engine_backend->initialize(info); !result.has_value()) [[unlikely]] {
            return unexpected(result.error());
        }
        if (engine_backend->rhi_device() == nullptr) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "The backend started but has no RHI device.");
        }
        std::unique_ptr<ComputeContext> context(new ComputeContext());
        context->backend_ = std::move(engine_backend);
        return context;
    }

    RHI::RhiDevice *ComputeContext::rhi_device() noexcept { return backend_ ? backend_->rhi_device() : nullptr; }

    RHI::RenderThreadingCapabilities ComputeContext::threading() const noexcept {
        return backend_ ? backend_->render_threading_capabilities() : RHI::RenderThreadingCapabilities{};
    }

    std::optional<GpuInfo> ComputeContext::gpu_info() const { return backend_ ? backend_->gpu_info() : std::nullopt; }

    void ComputeContext::wait_idle() noexcept {
        if (backend_) {
            backend_->wait_idle();
        }
    }

} // namespace SFT::Core
