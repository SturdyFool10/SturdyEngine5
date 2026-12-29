#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <memory>
#include <optional>
#include <string>
#pragma endregion

#include <Core/EngineBackend.hpp>

namespace SFT::Core {

    /// A graphics device for computing, with no window: its own `RHI::RhiDevice` on the GPU you pick, independent of the engine's renderer and of any
    /// other `ComputeContext`, so several can exist at once, on different GPUs or the same one.
    ///
    /// The device is the backend's own, and a backend says what it tolerates in `threading()`: where `requires_graphics_calls_on_owner_thread` is true (all
    /// of them today) the device may only be used from the thread that made it, and a caller on another thread has to hand its work to that one. Nothing
    /// here does that: it is done above, where the thread is owned (Rust `sturdy::compute::ComputeDevice`).
    ///
    /// Only the Vulkan backend can run without a window so far; for the others `create` fails with `GraphicsBackendErrorCode::Unsupported`.
    class ComputeContext {
      public:
        ComputeContext(const ComputeContext &) = delete;
        ComputeContext &operator=(const ComputeContext &) = delete;
        ~ComputeContext();

        /// Makes a device on the GPU whose stable device id is `physical_device_id` (empty: the backend's best), through `backend`.
        [[nodiscard]] static RendererExpected<std::unique_ptr<ComputeContext>> create(RHI::BackendType backend, std::string physical_device_id);

        [[nodiscard]] RHI::RhiDevice *rhi_device() noexcept;

        /// What the backend allows in the way of threads.
        [[nodiscard]] RHI::RenderThreadingCapabilities threading() const noexcept;

        [[nodiscard]] std::optional<GpuInfo> gpu_info() const;

        /// Blocks until the GPU has finished everything handed to it.
        void wait_idle() noexcept;

      private:
        ComputeContext() = default;
        std::unique_ptr<EngineBackend> backend_;
    };

} // namespace SFT::Core
