#include <Core/Metal/Xr/MetalXr.hpp>

#include <Foundation/Foundation.hpp>

namespace SFT::Core::Metal::Xr {

    u64 MetalXrBackend::native_image(const XrSwapchainImageBaseHeader &image) const {
        return static_cast<u64>(reinterpret_cast<std::uintptr_t>(reinterpret_cast<const XrSwapchainImageMetalKHR &>(image).texture));
    }

    SFT::XR::Expected<MetalRequirements> query_requirements(const SFT::XR::Instance &instance, XrSystemId system) {
        const auto get_requirements = instance.function<PFN_xrGetMetalGraphicsRequirementsKHR>("xrGetMetalGraphicsRequirementsKHR");
        if (get_requirements == nullptr) {
            return SFT::XR::fail(SFT::XR::ErrorKind::Unsupported, "the OpenXR runtime does not provide xrGetMetalGraphicsRequirementsKHR (XR_KHR_metal_enable)");
        }
        XrGraphicsRequirementsMetalKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_METAL_KHR};
        if (const XrResult result = get_requirements(instance.handle(), system, &requirements); XR_FAILED(result)) {
            return std::unexpected(SFT::XR::runtime_error(instance.api(), instance.handle(), result, "xrGetMetalGraphicsRequirementsKHR"));
        }
        if (requirements.metalDevice == nullptr) {
            return SFT::XR::fail(SFT::XR::ErrorKind::Runtime, "xrGetMetalGraphicsRequirementsKHR succeeded but named no Metal device");
        }
        return MetalRequirements{requirements.metalDevice};
    }

    XrGraphicsBindingMetalKHR make_binding(void *command_queue) noexcept {
        XrGraphicsBindingMetalKHR binding{XR_TYPE_GRAPHICS_BINDING_METAL_KHR};
        binding.commandQueue = command_queue;
        return binding;
    }

} // namespace SFT::Core::Metal::Xr
