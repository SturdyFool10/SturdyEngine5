#pragma once

#include <Core/EngineBackend.hpp>

#pragma region Imports
#include <memory>
#include <optional>
#include <unordered_map>
#pragma endregion

namespace SFT::Core::Metal {

    /// The Metal graphics backend: owns the RHI instance and device and one surface per window.
    ///
    /// EXPERIMENTAL. Written without access to Apple hardware; it has never been compiled or run. See plans/metal-backend.md.
    class MetalBackend final : public EngineBackend {
      public:
        ~MetalBackend() override;

        RendererExpected<RenderSurfaceHandle> initialize(const RendererCreateInfo &init) override;

        RendererExpected<RenderSurfaceHandle> create_window_surface(WindowManager::Window &window, u32 desired_frames_in_flight = 2) override;

        void destroy_window_surface(RenderSurfaceHandle surface) noexcept override;

        void on_surface_resize_needed(RenderSurfaceHandle surface, Extent2D extent) noexcept override;

        [[nodiscard]] RendererCapabilities capabilities() const noexcept override;

        [[nodiscard]] RHI::RenderThreadingCapabilities render_threading_capabilities() const noexcept override;

        [[nodiscard]] RHI::RhiDevice *rhi_device() noexcept override;

        [[nodiscard]] const RHI::RhiDevice *rhi_device() const noexcept override;

        [[nodiscard]] RendererExpected<RHI::SurfaceHandle> rhi_surface_for(RenderSurfaceHandle surface) override;

        [[nodiscard]] optional<GpuInfo> gpu_info() const override;

        void wait_idle() noexcept override;

      private:
        friend class ::SFT::Core::EngineBackend;

        explicit MetalBackend(ConstructorKey key);

        [[nodiscard]] RendererExpected<RenderSurfaceHandle> create_surface(WindowManager::Window &window);

        void destroy_resources() noexcept;

        RendererCapabilities capabilities_{};
        optional<RHI::AdapterInfo> adapter_info_{};
        std::unordered_map<WindowManager::WindowId, RHI::SurfaceHandle> surfaces_;
        std::unique_ptr<RHI::RhiInstance> instance_;
        std::unique_ptr<RHI::RhiDevice> device_;
        bool initialized_ = false;
    };

} // namespace SFT::Core::Metal
