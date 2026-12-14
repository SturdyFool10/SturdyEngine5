#pragma once

// Metal's side of an OpenXR session (`XR_KHR_metal_enable`), for runtimes on macOS that implement it. Apple's own headset (visionOS) does not use OpenXR and is
// out of scope. Plain C++ over opaque handles: an `id<MTLDevice>`, `id<MTLCommandQueue>` and `id<MTLTexture>` are passed as `void *` exactly as the extension
// defines them, so this file needs no Objective-C and the Metal backend wraps the handles.
//
// Order: `query_requirements` first (it names the `MTLDevice` the runtime renders on, which the engine must use), then `make_binding` with the command queue the
// engine submits graphics work to. The runtime's swapchain images are `MTLTexture`s the engine wraps without taking ownership.
//
// Written without a Mac or a Metal OpenXR runtime; see plans/vr-support.md.

#include <XR/Session.hpp>

#include <openxr/openxr_platform.h>

namespace SFT::Core::Metal::Xr {

    class MetalXrBackend final : public SFT::XR::GraphicsBackend {
      public:
        [[nodiscard]] std::string_view extension_name() const override { return XR_KHR_METAL_ENABLE_EXTENSION_NAME; }
        [[nodiscard]] XrStructureType swapchain_image_type() const override { return XR_TYPE_SWAPCHAIN_IMAGE_METAL_KHR; }
        [[nodiscard]] usize swapchain_image_size() const override { return sizeof(XrSwapchainImageMetalKHR); }
        /// The `id<MTLTexture>` as an integer (a retained-by-the-runtime reference: do not release it).
        [[nodiscard]] u64 native_image(const XrSwapchainImageBaseHeader &image) const override;
    };

    struct MetalRequirements {
        /// The `id<MTLDevice>` the runtime requires, as an opaque pointer. Not retained: the engine takes its own reference.
        void *metal_device = nullptr;
    };

    /// Asks the runtime which Metal device it renders on. Must be called before `Session::create`.
    ///
    /// @param instance Instance with `XR_KHR_metal_enable` enabled.
    /// @param system The headset.
    [[nodiscard]] SFT::XR::Expected<MetalRequirements> query_requirements(const SFT::XR::Instance &instance, XrSystemId system);

    /// The `XrGraphicsBindingMetalKHR` for `Session::create`.
    ///
    /// @param command_queue The `id<MTLCommandQueue>` graphics work is submitted to.
    /// @note This function does not throw exceptions.
    [[nodiscard]] XrGraphicsBindingMetalKHR make_binding(void *command_queue) noexcept;

} // namespace SFT::Core::Metal::Xr
