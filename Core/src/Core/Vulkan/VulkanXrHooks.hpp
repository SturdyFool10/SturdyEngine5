#pragma once

// How an XR runtime takes part in Vulkan instance and device creation (`XR_KHR_vulkan_enable2`): the runtime must create (or approve) the instance, name the
// physical device its compositor runs on, and create the device, so the engine routes those three steps through these functions when a session needs them.
// All three are optional; an empty one is simply not called and the engine does what it always did. The functions are the XR package's wrappers of
// `xrCreateVulkanInstanceKHR`, `xrGetVulkanGraphicsDevice2KHR` and `xrCreateVulkanDeviceKHR` (see Core/Vulkan/Xr/VulkanXr.hpp).

#include <volk.h>

#include <functional>

namespace SFT::Core::Vulkan {

    struct VulkanXrHooks {
        /// Replaces `vkCreateInstance`: the engine passes the finished create info (extensions, layers, application info); the runtime adds what it needs and
        /// creates the instance with `vkGetInstanceProcAddr` of the loader.
        std::function<VkResult(const VkInstanceCreateInfo &create_info, VkInstance &instance)> create_instance;

        /// Names the physical device the runtime requires. The engine uses exactly that device (it ignores its own scoring and any configured GPU id) and fails
        /// if it does not meet the engine's own minimum.
        std::function<VkResult(VkInstance instance, VkPhysicalDevice &physical_device)> select_physical_device;

        /// Replaces `vkCreateDevice`: the engine passes the finished create info; the runtime adds its extensions and creates the device.
        std::function<VkResult(VkPhysicalDevice physical_device, const VkDeviceCreateInfo &create_info, VkDevice &device)> create_device;
    };

} // namespace SFT::Core::Vulkan
