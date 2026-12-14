#include <Core/Vulkan/Xr/VulkanXr.hpp>

#include <Foundation/Foundation.hpp>

#include <format>

namespace SFT::Core::Vulkan::Xr {

    namespace {

        template <class Fn>
        [[nodiscard]] Fn resolve(const SFT::XR::Instance &instance, const char *name) {
            return reinterpret_cast<Fn>(instance.proc(name));
        }

    } // namespace

    u64 VulkanXrBackend::native_image(const XrSwapchainImageBaseHeader &image) const {
        // A VkImage is a dispatchable-free 64-bit handle (a pointer on 64-bit targets); its integer value is what the RHI's external-image import takes.
        return static_cast<u64>(reinterpret_cast<std::uintptr_t>(reinterpret_cast<const XrSwapchainImageVulkan2KHR &>(image).image));
    }

    SFT::XR::DensityMapImage VulkanXrBackend::density_map_image(const XrBaseInStructure &structure) const {
        const auto &foveation = reinterpret_cast<const XrSwapchainImageFoveationVulkanFB &>(structure);
        return SFT::XR::DensityMapImage{static_cast<u64>(reinterpret_cast<std::uintptr_t>(foveation.image)), foveation.width, foveation.height};
    }

    u32 vulkan_version_from_xr(XrVersion version) noexcept {
        return VK_MAKE_API_VERSION(0, static_cast<u32>(XR_VERSION_MAJOR(version)), static_cast<u32>(XR_VERSION_MINOR(version)), static_cast<u32>(XR_VERSION_PATCH(version)));
    }

    SFT::XR::Expected<VulkanRequirements> query_requirements(const SFT::XR::Instance &instance, XrSystemId system) {
        const auto get_requirements = resolve<PFN_xrGetVulkanGraphicsRequirements2KHR>(instance, "xrGetVulkanGraphicsRequirements2KHR");
        if (get_requirements == nullptr) {
            return SFT::XR::fail(SFT::XR::ErrorKind::Unsupported, "the OpenXR runtime does not provide xrGetVulkanGraphicsRequirements2KHR (XR_KHR_vulkan_enable2)");
        }
        XrGraphicsRequirementsVulkanKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
        if (const XrResult result = get_requirements(instance.handle(), system, &requirements); XR_FAILED(result)) {
            return std::unexpected(SFT::XR::runtime_error(instance.api(), instance.handle(), result, "xrGetVulkanGraphicsRequirements2KHR"));
        }
        VulkanRequirements out;
        out.min_api_version = vulkan_version_from_xr(requirements.minApiVersionSupported);
        out.max_api_version_supported = vulkan_version_from_xr(requirements.maxApiVersionSupported);
        Foundation::log_info("OpenXR runtime wants Vulkan {}.{}.{} or newer (supported up to {}.{}.{})", VK_API_VERSION_MAJOR(out.min_api_version),
                             VK_API_VERSION_MINOR(out.min_api_version), VK_API_VERSION_PATCH(out.min_api_version), VK_API_VERSION_MAJOR(out.max_api_version_supported),
                             VK_API_VERSION_MINOR(out.max_api_version_supported), VK_API_VERSION_PATCH(out.max_api_version_supported));
        return out;
    }

    SFT::XR::Expected<std::shared_ptr<VulkanXrHooks>> make_hooks(const SFT::XR::Instance &instance, XrSystemId system, PFN_vkGetInstanceProcAddr get_instance_proc_addr) {
        const auto create_instance = resolve<PFN_xrCreateVulkanInstanceKHR>(instance, "xrCreateVulkanInstanceKHR");
        const auto get_device = resolve<PFN_xrGetVulkanGraphicsDevice2KHR>(instance, "xrGetVulkanGraphicsDevice2KHR");
        const auto create_device = resolve<PFN_xrCreateVulkanDeviceKHR>(instance, "xrCreateVulkanDeviceKHR");
        if (create_instance == nullptr || get_device == nullptr || create_device == nullptr) {
            return SFT::XR::fail(SFT::XR::ErrorKind::Unsupported,
                                 "the OpenXR runtime does not provide xrCreateVulkanInstanceKHR / xrGetVulkanGraphicsDevice2KHR / xrCreateVulkanDeviceKHR (XR_KHR_vulkan_enable2)");
        }
        if (get_instance_proc_addr == nullptr) {
            return SFT::XR::fail(SFT::XR::ErrorKind::Contract, "make_hooks needs the loader's vkGetInstanceProcAddr");
        }

        // The hooks hold the OpenXR instance's handle and table, not the Instance object, so moving that object does not invalidate them.
        const XrInstance handle = instance.handle();
        const SFT::XR::OpenXrApi *api = &instance.api();
        auto hooks = std::make_shared<VulkanXrHooks>();

        hooks->create_instance = [=](const VkInstanceCreateInfo &create_info, VkInstance &out) -> VkResult {
            XrVulkanInstanceCreateInfoKHR info{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
            info.systemId = system;
            info.pfnGetInstanceProcAddr = get_instance_proc_addr;
            info.vulkanCreateInfo = &create_info;
            info.vulkanAllocator = nullptr;
            VkResult vulkan_result = VK_ERROR_INITIALIZATION_FAILED;
            if (const XrResult result = create_instance(handle, &info, &out, &vulkan_result); XR_FAILED(result)) {
                Foundation::log_error("{}", SFT::XR::runtime_error(*api, handle, result, "xrCreateVulkanInstanceKHR").message);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            return vulkan_result;
        };

        hooks->select_physical_device = [=](VkInstance vulkan_instance, VkPhysicalDevice &out) -> VkResult {
            XrVulkanGraphicsDeviceGetInfoKHR info{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
            info.systemId = system;
            info.vulkanInstance = vulkan_instance;
            if (const XrResult result = get_device(handle, &info, &out); XR_FAILED(result)) {
                Foundation::log_error("{}", SFT::XR::runtime_error(*api, handle, result, "xrGetVulkanGraphicsDevice2KHR").message);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            return VK_SUCCESS;
        };

        hooks->create_device = [=](VkPhysicalDevice physical_device, const VkDeviceCreateInfo &create_info, VkDevice &out) -> VkResult {
            XrVulkanDeviceCreateInfoKHR info{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
            info.systemId = system;
            info.createFlags = 0;
            info.pfnGetInstanceProcAddr = get_instance_proc_addr;
            info.vulkanPhysicalDevice = physical_device;
            info.vulkanCreateInfo = &create_info;
            info.vulkanAllocator = nullptr;
            VkResult vulkan_result = VK_ERROR_INITIALIZATION_FAILED;
            if (const XrResult result = create_device(handle, &info, &out, &vulkan_result); XR_FAILED(result)) {
                Foundation::log_error("{}", SFT::XR::runtime_error(*api, handle, result, "xrCreateVulkanDeviceKHR").message);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            return vulkan_result;
        };
        return hooks;
    }

    XrGraphicsBindingVulkan2KHR make_binding(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, u32 queue_family, u32 queue_index) noexcept {
        XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
        binding.instance = instance;
        binding.physicalDevice = physical_device;
        binding.device = device;
        binding.queueFamilyIndex = queue_family;
        binding.queueIndex = queue_index;
        return binding;
    }

} // namespace SFT::Core::Vulkan::Xr
