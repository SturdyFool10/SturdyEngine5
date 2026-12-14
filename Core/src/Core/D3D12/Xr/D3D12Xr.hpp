#pragma once

// Direct3D 12's side of an OpenXR session (`XR_KHR_D3D12_enable`): the swapchain image description, the adapter and feature level the runtime requires, and the
// binding that gives the runtime the device and the queue it synchronises with.
//
// Order: `query_requirements` first (the runtime refuses `xrCreateSession` otherwise); create the D3D12 device on the adapter whose LUID it names, at no lower than
// its feature level; then `make_binding` with that device and the direct queue the engine submits graphics work to. Unlike Vulkan the runtime does not take part in
// creating the device, so there is no hook: the engine's adapter choice is overridden by the LUID (`RendererCreateInfo::physical_device_id`).
//
// Windows only, and written without a Windows machine to compile on: see plans/vr-support.md for what has and has not been verified.

#include <XR/Session.hpp>

#include <d3d12.h>

#include <openxr/openxr_platform.h>

namespace SFT::Core::D3D12::Xr {

    class D3D12XrBackend final : public SFT::XR::GraphicsBackend {
      public:
        [[nodiscard]] std::string_view extension_name() const override { return XR_KHR_D3D12_ENABLE_EXTENSION_NAME; }
        [[nodiscard]] XrStructureType swapchain_image_type() const override { return XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR; }
        [[nodiscard]] usize swapchain_image_size() const override { return sizeof(XrSwapchainImageD3D12KHR); }
        /// The `ID3D12Resource *` of the image as an integer. The runtime owns the resource: the engine must wrap it without taking ownership, and follow the
        /// runtime's resource-state rules (images are acquired in `D3D12_RESOURCE_STATE_RENDER_TARGET` and must be handed back in it).
        [[nodiscard]] u64 native_image(const XrSwapchainImageBaseHeader &image) const override;
    };

    struct D3D12Requirements {
        /// The adapter's LUID as `LowPart | (HighPart << 32)`; match it against `DXGI_ADAPTER_DESC::AdapterLuid`.
        u64 adapter_luid = 0;
        /// The lowest `D3D_FEATURE_LEVEL` the device must be created with.
        u32 min_feature_level = 0;
    };

    /// Asks the runtime which adapter and feature level it needs. Must be called before `Session::create`.
    ///
    /// @param instance Instance with `XR_KHR_D3D12_enable` enabled.
    /// @param system The headset.
    [[nodiscard]] SFT::XR::Expected<D3D12Requirements> query_requirements(const SFT::XR::Instance &instance, XrSystemId system);

    /// The `XrGraphicsBindingD3D12KHR` for `Session::create`.
    ///
    /// @param device The device created on the required adapter.
    /// @param queue The direct queue graphics work is submitted to (the runtime waits on and signals against it).
    /// @note This function does not throw exceptions.
    [[nodiscard]] XrGraphicsBindingD3D12KHR make_binding(ID3D12Device *device, ID3D12CommandQueue *queue) noexcept;

} // namespace SFT::Core::D3D12::Xr
