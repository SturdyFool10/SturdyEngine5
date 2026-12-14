#pragma once

// Vulkan's side of an OpenXR session (`XR_KHR_vulkan_enable2`): the swapchain image description, the runtime's API-version requirements, the three hooks that let
// the runtime create the instance, choose the GPU and create the device, and the binding that ties the finished device to the session.
//
// Order matters and the runtime enforces it: `query_requirements` before anything else (the runtime refuses `xrCreateSession` otherwise), then the engine
// initialises its Vulkan backend with `make_hooks`' result in `RendererCreateInfo::xr_graphics_hooks`, then `make_binding` with what the backend created.

#include <Core/Vulkan/VulkanXrHooks.hpp>

#include <XR/Session.hpp>

#include <volk.h>

#include <memory>

// XR_USE_GRAPHICS_API_VULKAN is a compile definition of the Core target, not a #define here: the module-mode build hoists includes and would drop it.
#include <openxr/openxr_platform.h>

namespace SFT::Core::Vulkan::Xr {

    /// How Vulkan's swapchain images are described to the OpenXR layer.
    class VulkanXrBackend final : public SFT::XR::GraphicsBackend {
      public:
        [[nodiscard]] std::string_view extension_name() const override { return XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME; }
        [[nodiscard]] XrStructureType swapchain_image_type() const override { return XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR; }
        [[nodiscard]] usize swapchain_image_size() const override { return sizeof(XrSwapchainImageVulkan2KHR); }
        [[nodiscard]] u64 native_image(const XrSwapchainImageBaseHeader &image) const override;

        // XR_FB_foveation_vulkan: the runtime returns a VkImage fragment density map per swapchain image (VK_EXT_fragment_density_map on the app's side).
        [[nodiscard]] usize density_map_struct_size() const override { return sizeof(XrSwapchainImageFoveationVulkanFB); }
        [[nodiscard]] XrStructureType density_map_struct_type() const override { return XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB; }
        [[nodiscard]] SFT::XR::DensityMapImage density_map_image(const XrBaseInStructure &structure) const override;
    };

    /// The Vulkan versions the runtime accepts, as Vulkan API versions (`VK_MAKE_API_VERSION`).
    struct VulkanRequirements {
        u32 min_api_version = 0;
        /// The newest version the runtime has been tested on and is known to support; a newer instance usually works but is outside what it promises.
        u32 max_api_version_supported = 0;
    };

    /// Asks the runtime what Vulkan it needs. Must be called before `Session::create`.
    ///
    /// @param instance An OpenXR instance with `XR_KHR_vulkan_enable2` enabled.
    /// @param system The headset.
    ///
    /// @return The requirements, `Unsupported` if the extension's functions are missing, or the runtime's error.
    [[nodiscard]] SFT::XR::Expected<VulkanRequirements> query_requirements(const SFT::XR::Instance &instance, XrSystemId system);

    /// Hooks for `RendererCreateInfo::xr_graphics_hooks`: the engine's Vulkan backend then creates its instance, takes its GPU and creates its device through the
    /// runtime.
    ///
    /// @param instance The OpenXR instance (must outlive the hooks).
    /// @param system The headset.
    /// @param get_instance_proc_addr The loader's `vkGetInstanceProcAddr` (the same one the engine's own Vulkan loading uses; volk's).
    ///
    /// @return The hooks, `Unsupported` if the runtime lacks the extension's functions.
    [[nodiscard]] SFT::XR::Expected<std::shared_ptr<VulkanXrHooks>> make_hooks(const SFT::XR::Instance &instance, XrSystemId system,
                                                                               PFN_vkGetInstanceProcAddr get_instance_proc_addr);

    /// The `XrGraphicsBindingVulkan2KHR` for `Session::create`: the device the runtime and the engine now share.
    ///
    /// @param instance The Vulkan instance.
    /// @param physical_device The GPU.
    /// @param device The device.
    /// @param queue_family The family of the queue the engine submits graphics work to (the runtime synchronises with it).
    /// @param queue_index That queue's index in the family.
    ///
    /// @return The binding struct, valid as long as its inputs are.
    /// @note This function does not throw exceptions.
    [[nodiscard]] XrGraphicsBindingVulkan2KHR make_binding(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, u32 queue_family,
                                                           u32 queue_index) noexcept;

    /// A packed OpenXR version as a Vulkan API version.
    ///
    /// @param version `XR_MAKE_VERSION`-packed.
    /// @note This function does not throw exceptions.
    [[nodiscard]] u32 vulkan_version_from_xr(XrVersion version) noexcept;

} // namespace SFT::Core::Vulkan::Xr
