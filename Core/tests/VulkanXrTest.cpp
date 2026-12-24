// Vulkan's OpenXR glue (`XR_KHR_vulkan_enable2`), without a GPU or a headset: the swapchain image description, version conversion, the session binding, and the
// three hooks (create the instance, choose the GPU, create the device) driven by a fake runtime that implements the extension's functions with fake handles.
// What this cannot show is a real driver accepting what the runtime built; that needs a headset (plans/vr-support.md).

#include "../../XR/tests/FakeOpenXr.hpp"

#include <Core/Vulkan/Xr/VulkanXr.hpp>

#include <iostream>

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    using namespace SFT::Core::Vulkan;
    using namespace SFT::Core::Vulkan::Xr;

    // What the fake extension functions saw and what they answer.
    struct ExtensionLog {
        XrResult requirements_result = XR_SUCCESS;
        XrResult create_instance_result = XR_SUCCESS;
        VkResult create_instance_vk_result = VK_SUCCESS;
        XrResult get_device_result = XR_SUCCESS;
        XrResult create_device_result = XR_SUCCESS;
        VkResult create_device_vk_result = VK_SUCCESS;
        const VkInstanceCreateInfo *seen_instance_info = nullptr;
        const VkDeviceCreateInfo *seen_device_info = nullptr;
        VkInstance seen_instance_for_device = VK_NULL_HANDLE;
        VkPhysicalDevice seen_physical_for_create = VK_NULL_HANDLE;
        PFN_vkGetInstanceProcAddr seen_proc_addr = nullptr;
        XrSystemId seen_system = 0;
    } ext;

    VkInstance fake_vk_instance() { return reinterpret_cast<VkInstance>(std::uintptr_t{0x7001}); }
    VkPhysicalDevice fake_vk_physical() { return reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7002}); }
    VkDevice fake_vk_device() { return reinterpret_cast<VkDevice>(std::uintptr_t{0x7003}); }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetVulkanGraphicsRequirements2(XrInstance, XrSystemId, XrGraphicsRequirementsVulkanKHR *requirements) {
        requirements->minApiVersionSupported = XR_MAKE_VERSION(1, 1, 0);
        requirements->maxApiVersionSupported = XR_MAKE_VERSION(1, 4, 303);
        return ext.requirements_result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateVulkanInstance(XrInstance, const XrVulkanInstanceCreateInfoKHR *info, VkInstance *instance, VkResult *vulkan_result) {
        ext.seen_instance_info = info->vulkanCreateInfo;
        ext.seen_proc_addr = info->pfnGetInstanceProcAddr;
        ext.seen_system = info->systemId;
        *instance = fake_vk_instance();
        *vulkan_result = ext.create_instance_vk_result;
        return ext.create_instance_result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetVulkanGraphicsDevice2(XrInstance, const XrVulkanGraphicsDeviceGetInfoKHR *info, VkPhysicalDevice *physical) {
        ext.seen_instance_for_device = info->vulkanInstance;
        *physical = fake_vk_physical();
        return ext.get_device_result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateVulkanDevice(XrInstance, const XrVulkanDeviceCreateInfoKHR *info, VkDevice *device, VkResult *vulkan_result) {
        ext.seen_device_info = info->vulkanCreateInfo;
        ext.seen_physical_for_create = info->vulkanPhysicalDevice;
        *device = fake_vk_device();
        *vulkan_result = ext.create_device_vk_result;
        return ext.create_device_result;
    }

    bool provide_extension_functions = true;

    /// The fake runtime's `xrGetInstanceProcAddr`, plus the four `enable2` functions when `provide_extension_functions` is set.
    XRAPI_ATTR XrResult XRAPI_CALL gipa_with_vulkan(XrInstance instance, const char *name, PFN_xrVoidFunction *function) {
        if (provide_extension_functions) {
            const std::string text = name;
            if (text == "xrGetVulkanGraphicsRequirements2KHR") {
                *function = reinterpret_cast<PFN_xrVoidFunction>(&x_GetVulkanGraphicsRequirements2);
                return XR_SUCCESS;
            }
            if (text == "xrCreateVulkanInstanceKHR") {
                *function = reinterpret_cast<PFN_xrVoidFunction>(&x_CreateVulkanInstance);
                return XR_SUCCESS;
            }
            if (text == "xrGetVulkanGraphicsDevice2KHR") {
                *function = reinterpret_cast<PFN_xrVoidFunction>(&x_GetVulkanGraphicsDevice2);
                return XR_SUCCESS;
            }
            if (text == "xrCreateVulkanDeviceKHR") {
                *function = reinterpret_cast<PFN_xrVoidFunction>(&x_CreateVulkanDevice);
                return XR_SUCCESS;
            }
        }
        return f_GetInstanceProcAddr(instance, name, function);
    }

    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fake_vk_get_instance_proc_addr(VkInstance, const char *) { return nullptr; }

    SFT::XR::Expected<SFT::XR::Instance> make_instance() {
        SFT::XR::InstanceDesc desc;
        desc.application_name = "VulkanXrTest";
        desc.required_extensions = {"XR_KHR_vulkan_enable2"};
        return SFT::XR::Instance::create(&gipa_with_vulkan, desc);
    }

} // namespace

int main() {
    // ---- the swapchain image description ----
    {
        const VulkanXrBackend backend;
        check(backend.extension_name() == "XR_KHR_vulkan_enable2", "the extension is XR_KHR_vulkan_enable2");
        check(backend.swapchain_image_type() == XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR, "swapchain images are XrSwapchainImageVulkan2KHR");
        check(backend.swapchain_image_size() == sizeof(XrSwapchainImageVulkan2KHR), "the element size is the struct's");
        XrSwapchainImageVulkan2KHR image{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR};
        image.image = reinterpret_cast<VkImage>(std::uintptr_t{0xABCDEF});
        check(backend.native_image(reinterpret_cast<const XrSwapchainImageBaseHeader &>(image)) == 0xABCDEF, "the VkImage handle comes out as an integer");
    }

    // ---- the runtime's fragment density map (XR_FB_foveation_vulkan) ----
    {
        const VulkanXrBackend backend;
        check(backend.density_map_struct_size() == sizeof(XrSwapchainImageFoveationVulkanFB) && backend.density_map_struct_type() == XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB,
              "the density-map structure is XrSwapchainImageFoveationVulkanFB");
        XrSwapchainImageFoveationVulkanFB density{XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB};
        density.image = reinterpret_cast<VkImage>(std::uintptr_t{0x1234});
        density.width = 128;
        density.height = 96;
        const SFT::XR::DensityMapImage read = backend.density_map_image(reinterpret_cast<const XrBaseInStructure &>(density));
        check(read.image == 0x1234 && read.width == 128 && read.height == 96, "the density map's image and size are read from it");
    }

    // ---- version conversion ----
    check(vulkan_version_from_xr(XR_MAKE_VERSION(1, 3, 250)) == VK_MAKE_API_VERSION(0, 1, 3, 250), "an OpenXR version converts to the Vulkan encoding");
    check(vulkan_version_from_xr(XR_MAKE_VERSION(1, 0, 0)) == VK_API_VERSION_1_0, "1.0.0 is VK_API_VERSION_1_0");

    // ---- the session binding ----
    {
        const XrGraphicsBindingVulkan2KHR binding = make_binding(fake_vk_instance(), fake_vk_physical(), fake_vk_device(), 3, 1);
        check(binding.type == XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR && binding.instance == fake_vk_instance() && binding.physicalDevice == fake_vk_physical() &&
                  binding.device == fake_vk_device() && binding.queueFamilyIndex == 3 && binding.queueIndex == 1 && binding.next == nullptr,
              "the binding carries the shared device and the engine's graphics queue");
    }

    // ---- requirements ----
    {
        g.reset();
        g.offered_extensions = {"XR_KHR_vulkan_enable2"};
        auto instance = make_instance();
        check(instance.has_value(), "an instance is created with XR_KHR_vulkan_enable2");
        if (instance) {
            auto requirements = query_requirements(*instance, 7);
            check(requirements && requirements->min_api_version == VK_API_VERSION_1_1 && requirements->max_api_version_supported == VK_MAKE_API_VERSION(0, 1, 4, 303),
                  "the runtime's version range is read and converted");
            ext.requirements_result = XR_ERROR_RUNTIME_FAILURE;
            auto failed = query_requirements(*instance, 7);
            check(!failed && failed.error().result == XR_ERROR_RUNTIME_FAILURE && failed.error().message.cpp_string_view().find("xrGetVulkanGraphicsRequirements2KHR") != std::string::npos,
                  "a failing query is the runtime's error naming the call");
            ext.requirements_result = XR_SUCCESS;
        }
    }

    // ---- the hooks ----
    {
        g.reset();
        g.offered_extensions = {"XR_KHR_vulkan_enable2"};
        auto instance = make_instance();
        check(instance.has_value(), "instance for the hooks");
        if (instance) {
            auto hooks = make_hooks(*instance, 7, &fake_vk_get_instance_proc_addr);
            check(hooks.has_value() && *hooks && (*hooks)->create_instance && (*hooks)->select_physical_device && (*hooks)->create_device, "all three hooks are set");
            if (hooks && *hooks) {
                const VulkanXrHooks &h = **hooks;

                VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
                VkInstance created = VK_NULL_HANDLE;
                check(h.create_instance(instance_info, created) == VK_SUCCESS && created == fake_vk_instance(), "the instance hook returns the runtime-created instance");
                check(ext.seen_instance_info == &instance_info && ext.seen_proc_addr == &fake_vk_get_instance_proc_addr && ext.seen_system == 7,
                      "the engine's create info, the loader's proc address and the system reach the runtime");

                ext.create_instance_vk_result = VK_ERROR_EXTENSION_NOT_PRESENT;
                check(h.create_instance(instance_info, created) == VK_ERROR_EXTENSION_NOT_PRESENT, "the Vulkan result the runtime got from the driver is passed through");
                ext.create_instance_vk_result = VK_SUCCESS;
                ext.create_instance_result = XR_ERROR_RUNTIME_FAILURE;
                check(h.create_instance(instance_info, created) == VK_ERROR_INITIALIZATION_FAILED, "an OpenXR failure becomes an initialisation failure");
                ext.create_instance_result = XR_SUCCESS;

                VkPhysicalDevice physical = VK_NULL_HANDLE;
                check(h.select_physical_device(fake_vk_instance(), physical) == VK_SUCCESS && physical == fake_vk_physical() &&
                          ext.seen_instance_for_device == fake_vk_instance(),
                      "the runtime names the GPU for the instance it was given");
                ext.get_device_result = XR_ERROR_RUNTIME_FAILURE;
                check(h.select_physical_device(fake_vk_instance(), physical) == VK_ERROR_INITIALIZATION_FAILED, "a failing GPU query is an initialisation failure");
                ext.get_device_result = XR_SUCCESS;

                VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
                VkDevice device = VK_NULL_HANDLE;
                check(h.create_device(fake_vk_physical(), device_info, device) == VK_SUCCESS && device == fake_vk_device(), "the device hook returns the runtime-created device");
                check(ext.seen_device_info == &device_info && ext.seen_physical_for_create == fake_vk_physical(), "the engine's device create info and GPU reach the runtime");
                ext.create_device_vk_result = VK_ERROR_FEATURE_NOT_PRESENT;
                check(h.create_device(fake_vk_physical(), device_info, device) == VK_ERROR_FEATURE_NOT_PRESENT, "a driver refusal is passed through");
                ext.create_device_vk_result = VK_SUCCESS;
            }
            check(!make_hooks(*instance, 7, nullptr), "hooks need the loader's vkGetInstanceProcAddr");
        }
    }

    // ---- a runtime without the extension's functions ----
    {
        g.reset();
        provide_extension_functions = false;
        g.offered_extensions = {"XR_KHR_vulkan_enable2"};
        auto instance = make_instance();
        check(instance.has_value(), "instance without the extension functions");
        if (instance) {
            auto hooks = make_hooks(*instance, 7, &fake_vk_get_instance_proc_addr);
            check(!hooks && hooks.error().kind == SFT::XR::ErrorKind::Unsupported, "missing extension functions are Unsupported, not a null call");
            auto requirements = query_requirements(*instance, 7);
            check(!requirements && requirements.error().kind == SFT::XR::ErrorKind::Unsupported, "so is the requirements query");
        }
        provide_extension_functions = true;
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "VulkanXrTest: ok\n";
    return 0;
}
