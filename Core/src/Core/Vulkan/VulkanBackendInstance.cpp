

#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include "VulkanXrHooks.hpp"
#include "volk.h"
#include <Core/Vulkan/VulkanApiLevel.hpp>

#include <algorithm>
#include <format>
#include <string_view>
#include <vector>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <Core/Vulkan/VulkanBackend.hpp>
#include <Core/Vulkan/VulkanHelpers.hpp>
#include <Core/Vulkan/VulkanConstants.hpp>
#include <Core/GraphicsBackendError.hpp>
#include <Core/Renderer.hpp>
#include <WindowManager/WindowManager.hpp>

#include <tracy/Tracy.hpp>

using std::format;
using std::string_view;
using std::vector;

namespace SFT::Core::Vulkan {

    namespace {


        /// Performs the debug callback operation for `Vulkan` using the supplied arguments.
        ///
        /// @param severity `severity` value used by the operation.
        /// @param type Type value to inspect, select, or convert.
        /// @param pCallbackData Callable invoked by the operation.
        /// @param pUserData `pUserData` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
            VkDebugUtilsMessageSeverityFlagBitsEXT severity,
            VkDebugUtilsMessageTypeFlagsEXT type,
            const VkDebugUtilsMessengerCallbackDataEXT *pCallbackData,
            void *pUserData) {
            (void)type;
            (void)pUserData;
            switch (severity) {
                case VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT:
                    Foundation::log_debug("[VULKAN API]: {}", pCallbackData->pMessage);
                    break;
                case VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT:
                    Foundation::log_trace("[VULKAN API]: {}", pCallbackData->pMessage);
                    break;
                case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT:
                    Foundation::log_warn("[VULKAN API]: {}", pCallbackData->pMessage);
                    break;
                case VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT:
                case VK_DEBUG_UTILS_MESSAGE_SEVERITY_FLAG_BITS_MAX_ENUM_EXT:
                    Foundation::log_error("[VULKAN API]: {}", pCallbackData->pMessage);
                    break;
            }
            return VK_FALSE;
        }

    } // namespace

    /// Performs the create vulkan instance operation for `Vulkan` using the supplied arguments.
    ///
    /// @param init `init` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`, `GraphicsBackendErrorCode::InitializationFailed`, `GraphicsBackendErrorCode::Unsupported`.
    RendererResult VulkanBackend::createVulkanInstance(const RendererCreateInfo &init) {
        ZoneScopedN("VulkanBackend::createVulkanInstance");
        if (auto res = volkInitialize(); res != VK_SUCCESS) {
            // volk only fails when it cannot load the Vulkan loader library itself, so say what to look for.
#if defined(_WIN32)
            const char *loader = "vulkan-1.dll";
#elif defined(__APPLE__)
            const char *loader = "libvulkan.1.dylib / libMoltenVK.dylib";
#else
            const char *loader = "libvulkan.so.1";
#endif
            return graphics_backend_error(
                GraphicsBackendErrorCode::OperationFailed,
                vulkan_failure_message("volkInitialize", res,
                                       std::format("the Vulkan loader ({}) could not be loaded; install the GPU vendor's Vulkan driver "
                                                   "or the Vulkan loader package, or choose another graphics API",
                                                   loader)));
        }


        // Ask for the newest Vulkan the backend knows, but never more than the loader has: the instance version caps what every device on it can
        // use. A loader older than the floor cannot run the backend at all, which is worth saying plainly.
        const u32 loader_version = volkGetInstanceVersion();
        if (!vulkan_has_core(loader_version, VULKAN_MIN_API_VERSION)) {
            return graphics_backend_error(
                GraphicsBackendErrorCode::Unsupported,
                std::format("The installed Vulkan loader only supports Vulkan {}, and Vulkan {} or newer is required; update the GPU driver or "
                            "the Vulkan loader package, or choose another graphics API.",
                            vulkan_version_label(loader_version), vulkan_version_label(VULKAN_MIN_API_VERSION)));
        }
        instance_api_version_ = resolve_vulkan_api_version(loader_version, VULKAN_API_VERSION);
        Foundation::log_info("Vulkan loader supports {}; requesting Vulkan {} (minimum {}).", vulkan_version_label(loader_version),
                             vulkan_version_label(instance_api_version_), vulkan_version_label(VULKAN_MIN_API_VERSION));

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
        VkApplicationInfo appInfo{
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pApplicationName = "SturdyEngine Application",
            .apiVersion = instance_api_version_,
        };

        vector<const char *> extensions;
        if (init.window == nullptr && !init.headless) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed,
                                          "Vulkan instance creation requires a live window (or a headless request).");
        }
        // A headless instance asks for nothing to do with windows: no WSI extensions, and none of the surface extensions below either.
        if (init.window != nullptr) {
            auto extension_res = init.window->required_vulkan_instance_extensions();
            if (!extension_res) [[unlikely]] {
                return graphics_backend_error(GraphicsBackendErrorCode::OperationFailed,
                                              "Failed to query Vulkan WSI extensions from the window provider: " +
                                                  extension_res.error().message);
            }
            extensions = std::move(extension_res.value());
        }
        vector<const char *> requestedLayers{};


        u32 supported_instance_ext_count = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &supported_instance_ext_count, nullptr);
        vector<VkExtensionProperties> supported_instance_exts(supported_instance_ext_count);
        vkEnumerateInstanceExtensionProperties(nullptr, &supported_instance_ext_count, supported_instance_exts.data());

        auto add_supported_extension = [&](const char *name) {
            const bool supported = std::ranges::any_of(supported_instance_exts, [name](const VkExtensionProperties &ext) {
                return string_view{ext.extensionName} == string_view{name};
            });
            const bool already_requested = std::ranges::any_of(extensions, [name](const char *requested) {
                return string_view{requested} == string_view{name};
            });
            if (supported && !already_requested) {
                extensions.push_back(name);
            }
            return supported;
        };

        hdr_swapchain_colorspace_enabled_ = false;

        VkInstanceCreateFlags instance_flags = 0;
        if (add_supported_extension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
            instance_flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }
#if defined(__linux__)
        if (!init.headless) {
            add_supported_extension("VK_KHR_xlib_surface");
            add_supported_extension("VK_KHR_xcb_surface");
            add_supported_extension("VK_KHR_wayland_surface");
        }
#endif


        hdr_swapchain_colorspace_enabled_ = !init.headless && add_supported_extension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        if (static_cast<bool>(init.features.presentation.hdr_enabled) &&
            !hdr_swapchain_colorspace_enabled_) {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                          format("HDR presentation requires Vulkan instance extension {}.",
                                                 VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME));
        }


        surface_capabilities2_enabled_ = !init.headless && add_supported_extension(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);


        surface_maintenance1_enabled_ = !init.headless && add_supported_extension(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);

#if defined(DEBUG) || defined(_DEBUG)
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        requestedLayers.push_back("VK_LAYER_KHRONOS_validation");
        const auto severity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
#else
        const auto severity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
#endif

        VkDebugUtilsMessengerCreateInfoEXT debugInfo{
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = severity,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
            .pfnUserCallback = debugCallback,
        };

        VkInstanceCreateInfo instCreateInfo{
            .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            // The messenger struct is only valid when VK_EXT_debug_utils is enabled (Debug builds); chaining it otherwise is a spec violation.
            .pNext = std::ranges::any_of(extensions, [](const char *name) { return std::string_view{name} == VK_EXT_DEBUG_UTILS_EXTENSION_NAME; }) ? &debugInfo : nullptr,
            .flags = instance_flags,
            .pApplicationInfo = &appInfo,
            .enabledLayerCount = static_cast<u32>(requestedLayers.size()),
            .ppEnabledLayerNames = requestedLayers.data(),
            .enabledExtensionCount = static_cast<u32>(extensions.size()),
            .ppEnabledExtensionNames = extensions.data(),
        };
#pragma clang diagnostic pop

        // An XR runtime may create the instance itself (it adds the extensions its compositor needs); otherwise the engine does.
        const auto *xr_hooks = init.backend == RHI::BackendType::Vulkan ? static_cast<const VulkanXrHooks *>(init.xr_graphics_hooks) : nullptr;
        const VkResult instance_result = xr_hooks != nullptr && xr_hooks->create_instance ? xr_hooks->create_instance(instCreateInfo, this->vulkan_instance)
                                                                                           : vkCreateInstance(&instCreateInfo, nullptr, &this->vulkan_instance);
        if (instance_result != VK_SUCCESS) [[unlikely]] {
            return graphics_backend_error(
                GraphicsBackendErrorCode::InitializationFailed,
                vulkan_failure_message("vkCreateInstance", instance_result,
                                       instance_result == VK_ERROR_INCOMPATIBLE_DRIVER
                                           ? "no Vulkan driver supports the requested API version"
                                       : instance_result == VK_ERROR_EXTENSION_NOT_PRESENT
                                           ? "a required instance extension is not available (check the Vulkan loader and driver)"
                                       : instance_result == VK_ERROR_LAYER_NOT_PRESENT ? "a requested validation layer is not installed"
                                                                                       : ""));
        }

        loader_instance_created(this->vulkan_instance, init.headless);
        instance_counted_ = true;
        Foundation::log_info("Vulkan Instance Created...");
        return {};
    }

} // namespace SFT::Core::Vulkan
