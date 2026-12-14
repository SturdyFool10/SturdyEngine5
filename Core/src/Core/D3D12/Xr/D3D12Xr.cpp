#include <Core/D3D12/Xr/D3D12Xr.hpp>

#include <Foundation/Foundation.hpp>

namespace SFT::Core::D3D12::Xr {

    u64 D3D12XrBackend::native_image(const XrSwapchainImageBaseHeader &image) const {
        return static_cast<u64>(reinterpret_cast<std::uintptr_t>(reinterpret_cast<const XrSwapchainImageD3D12KHR &>(image).texture));
    }

    SFT::XR::Expected<D3D12Requirements> query_requirements(const SFT::XR::Instance &instance, XrSystemId system) {
        const auto get_requirements = instance.function<PFN_xrGetD3D12GraphicsRequirementsKHR>("xrGetD3D12GraphicsRequirementsKHR");
        if (get_requirements == nullptr) {
            return SFT::XR::fail(SFT::XR::ErrorKind::Unsupported, "the OpenXR runtime does not provide xrGetD3D12GraphicsRequirementsKHR (XR_KHR_D3D12_enable)");
        }
        XrGraphicsRequirementsD3D12KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};
        if (const XrResult result = get_requirements(instance.handle(), system, &requirements); XR_FAILED(result)) {
            return std::unexpected(SFT::XR::runtime_error(instance.api(), instance.handle(), result, "xrGetD3D12GraphicsRequirementsKHR"));
        }
        D3D12Requirements out;
        out.adapter_luid = static_cast<u64>(requirements.adapterLuid.LowPart) | (static_cast<u64>(static_cast<u32>(requirements.adapterLuid.HighPart)) << 32);
        out.min_feature_level = static_cast<u32>(requirements.minFeatureLevel);
        Foundation::log_info("OpenXR runtime wants the D3D12 adapter with LUID {:#x} at feature level {:#x} or higher", out.adapter_luid, out.min_feature_level);
        return out;
    }

    XrGraphicsBindingD3D12KHR make_binding(ID3D12Device *device, ID3D12CommandQueue *queue) noexcept {
        XrGraphicsBindingD3D12KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
        binding.device = device;
        binding.queue = queue;
        return binding;
    }

} // namespace SFT::Core::D3D12::Xr
