

#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include "volk.h"
#include "VulkanXrHooks.hpp"
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-extension"
#pragma clang diagnostic ignored "-Wnullability-completeness"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
#include <vk_mem_alloc.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <tracy/Tracy.hpp>

#include <Core/GraphicsBackendError.hpp>
#include <Core/Renderer.hpp>
#include <Core/Vulkan/VulkanAllocator.hpp>
#include <Core/Vulkan/VulkanBackend.hpp>
#include <Core/Vulkan/VulkanConstants.hpp>
#include <Core/Vulkan/VulkanDevice.hpp>
#include <Core/Vulkan/VulkanPhysicalDevice.hpp>
#include <Core/Vulkan/VulkanQueue.hpp>
#include <RHI/RHI.hpp>

using std::format;
using std::optional;
using std::string;
using std::vector;

namespace SFT::Core::Vulkan {

    namespace {

        /// Performs the feature set message operation for `Vulkan` using the supplied arguments.
        ///
        /// @param features `features` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] string feature_set_message(const RHI::FeatureSet &features) {
            string out;
            features.for_each([&](RHI::Feature feature) {
                if (!out.empty()) {
                    out += ", ";
                }
                out += RHI::feature_name(feature);
            });
            return out.empty() ? string{"none"} : out;
        }

        /// Largest heap backing a memory type that is both DEVICE_LOCAL and HOST_VISIBLE, in bytes, or
        /// 0 if no such type exists.
        ///
        /// @param memory Physical device memory properties to scan.
        ///
        /// @return See summary above.
        /// @note A pre-Resizable-BAR system typically exposes no such type at all, or only a small
        ///       (~256 MiB) legacy aperture; Resizable BAR exposes a much larger one (often the GPU's
        ///       full VRAM). This is purely a diagnostic — VMA already opportunistically places
        ///       suitable DeviceLocal buffer allocations there on its own (see VulkanRhiConvert.hpp's
        ///       to_vma()); nothing here gates that behavior.
        /// @note This function does not throw exceptions.
        [[nodiscard]] VkDeviceSize rebar_heap_size_bytes(const VkPhysicalDeviceMemoryProperties &memory) noexcept {
            VkDeviceSize largest = 0;
            constexpr VkMemoryPropertyFlags required =
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
            for (u32 type_index = 0; type_index < memory.memoryTypeCount; ++type_index) {
                const VkMemoryType &type = memory.memoryTypes[type_index];
                if ((type.propertyFlags & required) != required) {
                    continue;
                }
                largest = std::max(largest, memory.memoryHeaps[type.heapIndex].size);
            }
            return largest;
        }

        /// Returns the available queue count for this `Vulkan`.
        ///
        /// @param device Device used or affected by the operation.
        /// @param family `family` value used by the operation.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 available_queue_count(const VulkanPhysicalDevice &device, optional<u32> family) noexcept {
            if (!family || *family >= device.queue_families().size()) {
                return 0;
            }
            return device.queue_families()[*family].queueCount;
        }

        /// Returns the preferred lane count for this `Vulkan`.
        ///
        /// @param device Device used or affected by the operation.
        /// @param family `family` value used by the operation.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u32 preferred_lane_count(const VulkanPhysicalDevice &device, optional<u32> family) noexcept {
            const u32 count = available_queue_count(device, family);
            return count == 0 ? 0 : std::min(2u, count);
        }


        /// Finds dedicated queue family in the available state.
        ///
        /// @param device Device used or affected by the operation.
        /// @param required `required` value used by the operation.
        /// @param forbidden `forbidden` value used by the operation.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note This function does not throw exceptions.
        [[nodiscard]] optional<u32> find_dedicated_queue_family(const VulkanPhysicalDevice &device,
                                                                VkQueueFlags required,
                                                                VkQueueFlags forbidden) noexcept {
            const auto &families = device.queue_families();
            for (u32 i = 0; i < static_cast<u32>(families.size()); ++i) {
                const VkQueueFlags flags = families[i].queueFlags;
                if ((flags & required) == required && (flags & forbidden) == 0 && families[i].queueCount > 0) {
                    return i;
                }
            }
            return {};
        }

    } // namespace

    /// Finds the requested entry in the available state.
    ///
    /// @param init `init` value used by the operation.
    /// @param primary_surface Surface used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::Unsupported`, `GraphicsBackendErrorCode::InitializationFailed`.
    RendererResult VulkanBackend::findPhysicalDevice(const RendererCreateInfo &init, VkSurfaceKHR primary_surface) {
        ZoneScopedN("VulkanBackend::findPhysicalDevice");
        (void)init;
        auto devices_result = VulkanPhysicalDevice::enumerate(vulkan_instance);
        if (!devices_result.has_value()) [[unlikely]] {
            return graphics_backend_error(devices_result.error().code, devices_result.error().message);
        }

        for (const auto &candidate : *devices_result) {


            Foundation::log_info("Found GPU: {} [{}] ({}) ID={} score={:.1f}",
                                 candidate.name(),
                                 candidate.vendor_name(),
                                 candidate.type_name(),
                                 candidate.device_id(),
                                 candidate.score());
        }

        // A GPU that cannot run the backend is not a candidate: below the version floor, or (below 1.3, where it is an extension) without
        // synchronization2. Say so once per device, then pick among what is left, instead of choosing a GPU that is certain to fail device
        // creation. Dynamic rendering is optional: without it passes are recorded as render passes.
        const u32 instance_version = instance_api_version_;
        std::erase_if(*devices_result, [instance_version](const VulkanPhysicalDevice &candidate) {
            if (!vulkan_has_core(candidate.api_version(), VULKAN_MIN_API_VERSION)) {
                Foundation::log_warn("Vulkan: skipping '{}': its driver supports Vulkan {} and the backend needs {} or newer.", candidate.name(),
                                     vulkan_version_label(candidate.api_version()), vulkan_version_label(VULKAN_MIN_API_VERSION));
                return true;
            }
            const u32 version = apply_api_version_override(resolve_vulkan_api_version(candidate.api_version(), instance_version));
            if (!vulkan_has_core(version, VK_API_VERSION_1_3) && !candidate.supports_extension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME)) {
                Foundation::log_warn("Vulkan: skipping '{}': it runs Vulkan {} and lacks VK_KHR_synchronization2, which the backend needs there.",
                                     candidate.name(), vulkan_version_label(version));
                return true;
            }
            return false;
        });
        if (devices_result->empty()) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                          std::format("No GPU can run the Vulkan backend (it needs Vulkan {} or newer with dynamic rendering and "
                                                      "synchronization2); update the GPU driver or choose another graphics API.",
                                                      vulkan_version_label(VULKAN_MIN_API_VERSION)));
        }

        auto best = devices_result->end();
        const auto *xr_hooks = init.backend == RHI::BackendType::Vulkan ? static_cast<const VulkanXrHooks *>(init.xr_graphics_hooks) : nullptr;
        if (xr_hooks != nullptr && xr_hooks->select_physical_device) {
            // The XR runtime's compositor runs on one GPU and the application must render on that same one, whatever the engine would have chosen.
            VkPhysicalDevice required = VK_NULL_HANDLE;
            if (const VkResult result = xr_hooks->select_physical_device(vulkan_instance, required); result != VK_SUCCESS) {
                return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed,
                                              vulkan_failure_message("the XR runtime's physical device query", result, ""));
            }
            best = std::ranges::find_if(*devices_result, [&](const VulkanPhysicalDevice &candidate) { return candidate.vk_handle() == required; });
            if (best == devices_result->end()) {
                return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                              "The GPU the XR runtime requires cannot run the Vulkan backend (it needs Vulkan 1.3-level dynamic rendering and "
                                              "synchronization2); update that GPU's driver or use another headset runtime.");
            }
        } else if (!init.physical_device_id.empty()) {
            best = std::ranges::find_if(*devices_result, [&](const VulkanPhysicalDevice &candidate) {
                return candidate.stable_device_id() == init.physical_device_id;
            });
            if (best == devices_result->end()) {
                return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                              "The selected physical GPU is not available through Vulkan.");
            }
        } else {
            best = std::ranges::max_element(*devices_result, {}, &VulkanPhysicalDevice::score);
        }
        physicalDevice = std::move(*best);
        api_version_ = apply_api_version_override(resolve_vulkan_api_version(physicalDevice.api_version(), instance_api_version_));
        Foundation::log_info("Selected GPU: {} [{}] driver={} Vulkan API={} (running at Vulkan {}: {})",
                             physicalDevice.name(),
                             physicalDevice.vendor_name(),
                             physicalDevice.driver_version_string(),
                             physicalDevice.api_version_string(),
                             vulkan_version_label(api_version_),
                             vulkan_has_core(api_version_, VK_API_VERSION_1_3)
                                 ? "synchronization2 (and dynamic rendering, where present) from core"
                                 : "synchronization2 (and dynamic rendering, where present) through their extensions");


        if (primary_surface == VK_NULL_HANDLE) {
            // headless: there is no swapchain to have a format for
            return {};
        }
        auto surface_formats_result = this->physicalDevice.surface_formats(primary_surface);
        if (!surface_formats_result.has_value()) [[unlikely]] {
            return graphics_backend_error(surface_formats_result.error().code,
                                          format("Physical Device Selection failed at checking surface formats: {}",
                                                 surface_formats_result.error().message));
        }

        if (!std::ranges::contains(*surface_formats_result, SWAPCHAIN_FORMAT, &VkSurfaceFormatKHR::format)) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Physical Device Selection failed at checking surface formats");
        }

        return {};
    }

    namespace {

        /// A core Vulkan 1.0 device feature and the RHI feature it is. Reported when the device has it, and switched on when it was negotiated.
        struct CoreFeatureMapping {
            RHI::Feature feature;
            VkBool32 VkPhysicalDeviceFeatures::*member;
        };

        /// Only the core features `RHI::wanted_features()` has a use for (see there); the rest of the core feature list is left alone.
        constexpr CoreFeatureMapping kCoreDeviceFeatures[] = {
            {RHI::Feature::FullDrawIndexUint32, &VkPhysicalDeviceFeatures::fullDrawIndexUint32},
            {RHI::Feature::ImageCubeArray, &VkPhysicalDeviceFeatures::imageCubeArray},
            {RHI::Feature::IndependentBlend, &VkPhysicalDeviceFeatures::independentBlend},
            {RHI::Feature::MultiDrawIndirect, &VkPhysicalDeviceFeatures::multiDrawIndirect},
            {RHI::Feature::DrawIndirectFirstInstance, &VkPhysicalDeviceFeatures::drawIndirectFirstInstance},
            {RHI::Feature::DepthClamp, &VkPhysicalDeviceFeatures::depthClamp},
            {RHI::Feature::DepthBiasClamp, &VkPhysicalDeviceFeatures::depthBiasClamp},
            {RHI::Feature::DepthBoundsTest, &VkPhysicalDeviceFeatures::depthBounds},
            {RHI::Feature::AnisotropicFiltering, &VkPhysicalDeviceFeatures::samplerAnisotropy},
            {RHI::Feature::TextureCompressionBC, &VkPhysicalDeviceFeatures::textureCompressionBC},
            {RHI::Feature::StorageImageReadWithoutFormat, &VkPhysicalDeviceFeatures::shaderStorageImageReadWithoutFormat},
            {RHI::Feature::StorageImageWriteWithoutFormat, &VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat},
            {RHI::Feature::StorageImageExtendedFormats, &VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats},
        };

    } // namespace

    /// Performs the discover graphics queue operation for `Vulkan` using the supplied arguments.
    ///
    /// @param init `init` value used by the operation.
    /// @param primary_surface Surface used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::InitializationFailed`.
    RendererResult VulkanBackend::discoverGraphicsQueue(const RendererCreateInfo &init, VkSurfaceKHR primary_surface) {
        ZoneScopedN("VulkanBackend::discoverGraphicsQueue");
        (void)init;
        if (auto res = this->physicalDevice.findGraphicsQueue(primary_surface); !res.has_value()) [[unlikely]] {
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Your GPU is apparently not Vulkan Compliant!! the Vulkan spec guarantees one graphics queue and we found zero");
        }
        Foundation::log_info("Successfully got a graphics queue from the physical device!");
        return {};
    }

    namespace {

        /// What the physical device reports it can do, as one `vkGetPhysicalDeviceFeatures2` chain. The structs link to each other by address, so
        /// the object is neither copyable nor movable: it is built once and read.
        struct SupportedFeatures {
            const bool core13;
            const bool core14;
            VkPhysicalDevicePresentTimingFeaturesEXT supportedPresentTimingFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT,
                .pNext = nullptr};
            VkPhysicalDevicePresentWait2FeaturesKHR supportedPresentWait2Features{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR,
                .pNext = &supportedPresentTimingFeatures};
            VkPhysicalDevicePresentId2FeaturesKHR supportedPresentId2Features{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR,
                .pNext = &supportedPresentWait2Features};
            VkPhysicalDevicePresentWaitFeaturesKHR supportedPresentWaitFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
                .pNext = &supportedPresentId2Features};
            VkPhysicalDevicePresentIdFeaturesKHR supportedPresentIdFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
                .pNext = &supportedPresentWaitFeatures};
            VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR supportedPresentModeFifoLatestReadyFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_MODE_FIFO_LATEST_READY_FEATURES_KHR,
                .pNext = &supportedPresentIdFeatures};


            // Shader Execution Reordering. Note this only ever gates whether shader code may use the
            // reorder intrinsic (Slang/HLSL/GLSL HitObject-style API) -- there is no CPU-side command or
            // pipeline state for it, unlike every other feature this session. See the feature-detection
            // block below for the fuller caveat on this extension's confidence level.
            VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT supportedInvocationReorderFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_EXT,
                .pNext = &supportedPresentModeFifoLatestReadyFeatures,
            };
            VkPhysicalDeviceOpacityMicromapFeaturesEXT supportedOpacityMicromapFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT,
                .pNext = &supportedInvocationReorderFeatures,
            };
            VkPhysicalDeviceFragmentShadingRateFeaturesKHR supportedFragmentShadingRateFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR,
                .pNext = &supportedOpacityMicromapFeatures,
            };
            VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR supportedSwapchainMaintenance1Features{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR,
                .pNext = &supportedFragmentShadingRateFeatures,
            };
            VkPhysicalDeviceRayQueryFeaturesKHR supportedRayQueryFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
                .pNext = &supportedSwapchainMaintenance1Features,
            };
            VkPhysicalDeviceRayTracingPipelineFeaturesKHR supportedRayTracingPipelineFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
                .pNext = &supportedRayQueryFeatures,
            };
            VkPhysicalDeviceAccelerationStructureFeaturesKHR supportedAccelerationStructureFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
                .pNext = &supportedRayTracingPipelineFeatures,
            };
            VkPhysicalDeviceMeshShaderFeaturesEXT supportedMeshFeatures{
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
                .pNext = &supportedAccelerationStructureFeatures,
            };
            // Core feature structs exist only up to the version the device runs at; below it the same features come from the extension structs. A
            // struct the device does not know would be left unfilled, which would read as "unsupported".
            VkPhysicalDeviceVulkan14Features supportedFeatures14{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
            VkPhysicalDeviceVulkan13Features supportedFeatures13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceDynamicRenderingFeaturesKHR supportedDynamicRenderingKhr{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR};
            VkPhysicalDeviceSynchronization2FeaturesKHR supportedSynchronization2Khr{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR};
            VkPhysicalDeviceExtendedDynamicStateFeaturesEXT supportedExtendedDynamicState{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
            VkPhysicalDeviceExtendedDynamicState2FeaturesEXT supportedExtendedDynamicState2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
            VkPhysicalDeviceVulkan12Features supportedFeatures12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceVulkan11Features supportedFeatures11{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &supportedFeatures12};
            VkPhysicalDeviceFeatures2 supportedFeatures{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &supportedFeatures11};
            bool dynamic_rendering_supported = false;
            bool synchronization2_supported = false;

            SupportedFeatures(const SupportedFeatures &) = delete;
            SupportedFeatures &operator=(const SupportedFeatures &) = delete;

            SupportedFeatures(const VulkanPhysicalDevice &device, u32 api_version)
                : core13(vulkan_has_core(api_version, VK_API_VERSION_1_3)),
                  core14(vulkan_has_core(api_version, VK_API_VERSION_1_4)) {
                void *supported_chain = &supportedMeshFeatures;
                if (core14) {
                    supportedFeatures14.pNext = supported_chain;
                    supported_chain = &supportedFeatures14;
                }
                if (core13) {
                    supportedFeatures13.pNext = supported_chain;
                    supported_chain = &supportedFeatures13;
                } else {
                    if (device.supports_extension(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME)) {
                        supportedDynamicRenderingKhr.pNext = supported_chain;
                        supported_chain = &supportedDynamicRenderingKhr;
                    }
                    if (device.supports_extension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME)) {
                        supportedSynchronization2Khr.pNext = supported_chain;
                        supported_chain = &supportedSynchronization2Khr;
                    }
                    if (device.supports_extension(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) {
                        supportedExtendedDynamicState.pNext = supported_chain;
                        supported_chain = &supportedExtendedDynamicState;
                    }
                    if (device.supports_extension(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME)) {
                        supportedExtendedDynamicState2.pNext = supported_chain;
                        supported_chain = &supportedExtendedDynamicState2;
                    }
                }
                supportedFeatures12.pNext = supported_chain;
                device.query_features2(supportedFeatures);

                dynamic_rendering_supported =
                    !dynamic_rendering_disabled_by_environment() &&
                    (core13 ? supportedFeatures13.dynamicRendering == VK_TRUE
                            : (device.supports_extension(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) &&
                               supportedDynamicRenderingKhr.dynamicRendering == VK_TRUE));
                synchronization2_supported =
                    core13 ? supportedFeatures13.synchronization2 == VK_TRUE
                           : (device.supports_extension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME) &&
                              supportedSynchronization2Khr.synchronization2 == VK_TRUE);
            }
        };

        /// Fails when the device lacks a feature the backend cannot run without.
        [[nodiscard]] RendererResult check_required_device_features(const SupportedFeatures &s, u32 api_version) {
            if (not s.synchronization2_supported or not s.supportedFeatures12.timelineSemaphore or not s.supportedFeatures12.bufferDeviceAddress)
                [[unlikely]] {
                return graphics_backend_error(
                    GraphicsBackendErrorCode::InitializationFailed,
                    std::format("Required Vulkan features missing on this Vulkan {} device: synchronization2{}{}, timelineSemaphore, and "
                                "bufferDeviceAddress are all required.",
                                vulkan_version_label(api_version),
                                s.core13 ? "" : " (VK_KHR_synchronization2)", s.synchronization2_supported ? "" : " [missing]"));
            }
            if (!s.dynamic_rendering_supported) {
                Foundation::log_info("Vulkan: dynamic rendering is not available on this device; the backend will record passes as render passes.");
            }

            if (not s.supportedFeatures11.shaderDrawParameters) [[unlikely]] {
                return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed,
                                              "Required Vulkan feature missing: shaderDrawParameters.");
            }
            return {};
        }

        /// The features the device offers that need no extension of their own: core Vulkan, subgroup operations, timestamps.
        [[nodiscard]] RHI::FeatureSet supported_core_rhi_features(const VulkanPhysicalDevice &device, const SupportedFeatures &s) {
            RHI::FeatureSet supported_rhi_features = RHI::features_of({
                RHI::Feature::TimelineSynchronization,
                RHI::Feature::Synchronization2,
                RHI::Feature::ShaderDrawParameters,

                RHI::Feature::RenderBundles,
                RHI::Feature::BufferDeviceAddress,
            });
            if (s.dynamic_rendering_supported) {
                supported_rhi_features.set(RHI::Feature::DynamicRendering);
            }
            // Subgroup (wave) operations are core in Vulkan 1.1 and need no feature to enable: what matters is whether compute shaders may use
            // the basic and ballot operations (wave-aggregated atomics, prefix counts), which is what the renderer's shaders ask for.
            {
                VkPhysicalDeviceSubgroupProperties subgroup{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
                VkPhysicalDeviceProperties2 properties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup};
                vkGetPhysicalDeviceProperties2(device.vk_handle(), &properties2);
                constexpr VkSubgroupFeatureFlags needed = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
                if ((subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0 && (subgroup.supportedOperations & needed) == needed &&
                    subgroup.subgroupSize >= 4) {
                    supported_rhi_features.set(RHI::Feature::SubgroupOperations);
                }
            }
            if (s.supportedFeatures.features.imageCubeArray) {
                supported_rhi_features.set(RHI::Feature::ImageCubeArray);
            }
            if (s.supportedFeatures.features.depthBounds) {
                supported_rhi_features.set(RHI::Feature::DepthBoundsTest);
            }
            // The core device features that are wanted (kCoreDeviceFeatures), reported as what they are. Each is only a switch on the device:
            // enabling it costs nothing until a shader or pipeline uses it.
            for (const CoreFeatureMapping &mapping : kCoreDeviceFeatures) {
                if (s.supportedFeatures.features.*(mapping.member) == VK_TRUE) {
                    supported_rhi_features.set(mapping.feature);
                }
            }
            const auto report_if = [&](RHI::Feature feature, bool supported) {
                if (supported) {
                    supported_rhi_features.set(feature);
                }
            };
            report_if(RHI::Feature::HostQueryReset, s.supportedFeatures12.hostQueryReset);
            report_if(RHI::Feature::DrawIndirectCount, s.supportedFeatures12.drawIndirectCount);
            report_if(RHI::Feature::SeparateDepthStencilLayouts, s.supportedFeatures12.separateDepthStencilLayouts);
            // Min/max reduction needs linear filtering with reduction on the formats it is used with; the Hi-Z pyramid (R32Float) is the one that matters.
            {
                VkFormatProperties r32{};
                vkGetPhysicalDeviceFormatProperties(device.vk_handle(), VK_FORMAT_R32_SFLOAT, &r32);
                constexpr VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                                        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT;
                report_if(RHI::Feature::SamplerFilterMinMax,
                          s.supportedFeatures12.samplerFilterMinmax == VK_TRUE && (r32.optimalTilingFeatures & needed) == needed);
            }
            // fp16 arithmetic in shaders together with the 16-bit storage the data is read and written through.
            report_if(RHI::Feature::ShaderFloat16, s.supportedFeatures12.shaderFloat16 == VK_TRUE && s.supportedFeatures11.storageBuffer16BitAccess == VK_TRUE &&
                                                       s.supportedFeatures11.uniformAndStorageBuffer16BitAccess == VK_TRUE);
            report_if(RHI::Feature::PushDescriptors, s.core14 && s.supportedFeatures14.pushDescriptor == VK_TRUE);
            // Multiview (VK_KHR_multiview, core since 1.1) is recorded through dynamic rendering's viewMask, so it is only reported where dynamic rendering is used.
            report_if(RHI::Feature::Multiview, s.supportedFeatures11.multiview == VK_TRUE && s.dynamic_rendering_supported);
            if (s.core13) {
                // Core since 1.3 and always usable then; below it they come from extensions, enabled further down where the device has them.
                supported_rhi_features.set(RHI::Feature::ExtendedDynamicState).set(RHI::Feature::ExtendedDynamicState2);
            } else {
                report_if(RHI::Feature::ExtendedDynamicState, s.supportedExtendedDynamicState.extendedDynamicState);
                report_if(RHI::Feature::ExtendedDynamicState2, s.supportedExtendedDynamicState2.extendedDynamicState2);
            }
            // Core Vulkan: timestampComputeAndGraphics guarantees timestamp writes on every graphics and compute queue,
            // which is all the renderer's GPU pass timings (FrameTimings) need. Without it the feature stays off and the
            // renderer skips GPU timing, exactly as on WebGPU.
            if (device.properties().limits.timestampComputeAndGraphics &&
                device.properties().limits.timestampPeriod > 0.0f) {
                supported_rhi_features.set(RHI::Feature::TimestampQueries);
            }
            return supported_rhi_features;
        }

        void add_shading_rate_features(RHI::FeatureSet &supported_rhi_features, const SupportedFeatures &s) {
            if (s.supportedFragmentShadingRateFeatures.pipelineFragmentShadingRate) {
                supported_rhi_features.set(RHI::Feature::VariableRateShading);
                supported_rhi_features.set(RHI::Feature::PipelineFragmentShadingRate);
            }
            if (s.supportedFragmentShadingRateFeatures.primitiveFragmentShadingRate) {
                supported_rhi_features.set(RHI::Feature::PrimitiveFragmentShadingRate);
            }
            // A shading rate attachment is chained into a dynamic rendering pass; render passes would need their own subpass description for it.
            if (s.supportedFragmentShadingRateFeatures.attachmentFragmentShadingRate && s.dynamic_rendering_supported) {
                supported_rhi_features.set(RHI::Feature::AttachmentFragmentShadingRate);
            }
        }

        void add_bindless_features(RHI::FeatureSet &supported_rhi_features, const SupportedFeatures &s) {
            const bool supports_bindless_descriptor_heap =
                s.supportedFeatures12.descriptorIndexing &&
                s.supportedFeatures12.runtimeDescriptorArray &&
                s.supportedFeatures12.descriptorBindingVariableDescriptorCount &&
                s.supportedFeatures12.descriptorBindingPartiallyBound &&
                s.supportedFeatures12.descriptorBindingSampledImageUpdateAfterBind &&
                s.supportedFeatures12.shaderSampledImageArrayNonUniformIndexing;
            if (supports_bindless_descriptor_heap) {
                supported_rhi_features
                    .set(RHI::Feature::BindlessResources)
                    .set(RHI::Feature::DescriptorIndexing)
                    .set(RHI::Feature::RuntimeDescriptorArrays)
                    .set(RHI::Feature::DescriptorBindingVariableCount)
                    .set(RHI::Feature::DescriptorBindingPartiallyBound)
                    .set(RHI::Feature::DescriptorBindingUpdateAfterBind)
                    .set(RHI::Feature::NonUniformResourceIndexing)
                    .set(RHI::Feature::SampledImageArrayNonUniformIndexing);
            }
        }

        void add_mesh_and_ray_tracing_features(RHI::FeatureSet &supported_rhi_features, const VulkanPhysicalDevice &device,
                                               const SupportedFeatures &s) {
            const bool supports_mesh_shader = device.supports_extension(VK_EXT_MESH_SHADER_EXTENSION_NAME) &&
                                              s.supportedMeshFeatures.meshShader;
            const bool supports_task_shader = supports_mesh_shader && s.supportedMeshFeatures.taskShader;
            if (supports_mesh_shader) {
                supported_rhi_features.set(RHI::Feature::MeshShader);
            }
            if (supports_task_shader) {
                supported_rhi_features.set(RHI::Feature::TaskShader);
            }
            const bool supports_acceleration_structures =
                device.supports_extension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
                device.supports_extension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) &&
                s.supportedAccelerationStructureFeatures.accelerationStructure;
            const bool supports_ray_tracing_pipeline = supports_acceleration_structures &&
                                                       device.supports_extension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) &&
                                                       s.supportedRayTracingPipelineFeatures.rayTracingPipeline;
            const bool supports_ray_query = supports_acceleration_structures &&
                                            device.supports_extension(VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
                                            s.supportedRayQueryFeatures.rayQuery;
            if (supports_acceleration_structures) {
                supported_rhi_features.set(RHI::Feature::AccelerationStructures);
            }
            if (supports_ray_tracing_pipeline) {
                supported_rhi_features.set(RHI::Feature::RayTracingPipeline);
            }
            if (supports_ray_query) {
                supported_rhi_features.set(RHI::Feature::RayQuery);
            }
        }

        /// Presentation timing, present ids and waits, fifo-latest-ready and swapchain maintenance; records which present-timing family the device
        /// offers in `present_timing_support`.
        void add_presentation_features(RHI::FeatureSet &supported_rhi_features, const VulkanPhysicalDevice &device, const SupportedFeatures &s,
                                       bool surface_capabilities2_enabled, bool surface_maintenance1_enabled,
                                       VulkanBackend::PresentTimingSupport &present_timing_support) {
            if (device.supports_extension(VK_KHR_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME) &&
                s.supportedPresentModeFifoLatestReadyFeatures.presentModeFifoLatestReady) {
                supported_rhi_features.set(RHI::Feature::PresentModeFifoLatestReady);
            }
            {
                const bool id2 = device.supports_extension(VK_KHR_PRESENT_ID_2_EXTENSION_NAME) &&
                                 s.supportedPresentId2Features.presentId2 && surface_capabilities2_enabled;
                const bool wait2 = id2 && device.supports_extension(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME) &&
                                   s.supportedPresentWait2Features.presentWait2;
                const bool id1 = device.supports_extension(VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
                                 s.supportedPresentIdFeatures.presentId;
                const bool wait1 = id1 && device.supports_extension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME) &&
                                   s.supportedPresentWaitFeatures.presentWait;
                if (id2 || id1) {
                    supported_rhi_features.set(RHI::Feature::PresentId);
                }
                if (wait2 || wait1) {
                    supported_rhi_features.set(RHI::Feature::PresentWait);
                }
                if (id2 && device.supports_extension(VK_EXT_PRESENT_TIMING_EXTENSION_NAME) &&
                    s.supportedPresentTimingFeatures.presentTiming) {
                    supported_rhi_features.set(RHI::Feature::PresentTiming);
                }
                present_timing_support = VulkanBackend::PresentTimingSupport{
                    .present_id2 = id2,
                    .present_wait2 = wait2,
                    .present_id = id1,
                    .present_wait = wait1,
                    .present_at_absolute_time = s.supportedPresentTimingFeatures.presentAtAbsoluteTime == VK_TRUE,
                    .present_at_relative_time = s.supportedPresentTimingFeatures.presentAtRelativeTime == VK_TRUE,
                };
            }
            if (surface_maintenance1_enabled &&
                device.supports_extension(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME) &&
                s.supportedSwapchainMaintenance1Features.swapchainMaintenance1) {
                supported_rhi_features.set(RHI::Feature::SwapchainMaintenance);
            }
        }

        /// Features that are an extension and nothing more: external memory and semaphores, full-screen exclusive, conservative rasterization,
        /// sample locations, opacity micromaps, invocation reordering.
        void add_extension_features(RHI::FeatureSet &supported_rhi_features, const VulkanPhysicalDevice &device, const SupportedFeatures &s,
                                    bool surface_capabilities2_enabled) {
    #if defined(_WIN32)

            if (device.supports_extension("VK_KHR_external_memory_win32")) {
                supported_rhi_features.set(RHI::Feature::ExternalMemory).set(RHI::Feature::ExternalMemoryWin32);
            }
            if (device.supports_extension("VK_KHR_external_semaphore_win32")) {
                supported_rhi_features.set(RHI::Feature::ExternalSemaphore).set(RHI::Feature::ExternalSemaphoreWin32);
            }

            if (surface_capabilities2_enabled &&
                device.supports_extension("VK_EXT_full_screen_exclusive")) {
                supported_rhi_features.set(RHI::Feature::FullScreenExclusive);
            }
    #endif
            if (device.supports_extension("VK_EXT_conservative_rasterization")) {
                supported_rhi_features.set(RHI::Feature::ConservativeRasterization);
            }
            if (device.supports_extension("VK_EXT_sample_locations")) {
                supported_rhi_features.set(RHI::Feature::SampleLocations);
            }
            // The vkGetPhysicalDeviceFeatures2 bit alone isn't sufficient here: unlike every other
            // extension in this file, these two weren't also gated on supports_extension(), so a driver
            // that answers the feature query with VK_TRUE for a struct type it doesn't truly implement
            // (observed on an AMD RX 9070, driver 2.0.395) got the extension requested at vkCreateDevice
            // time anyway, which Vulkan rejects outright with VK_ERROR_EXTENSION_NOT_PRESENT.
            if (s.supportedOpacityMicromapFeatures.micromap &&
                device.supports_extension(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME)) {
                supported_rhi_features.set(RHI::Feature::OpacityMicromap);
            }
            // Unlike every other feature this session, enabling this bit does not unlock any RHI-level
            // command or pipeline state; it only tells shader code (Slang/HLSL/GLSL) that the
            // HitObject-style reorder intrinsic is safe to call. No Slang stdlib support for that
            // intrinsic exists in this engine yet, so setting this bit is necessary-but-not-sufficient
            // for a shader to actually use SER today -- see Feature::RayTracingInvocationReorder's own
            // doc comment in Features.hpp for the fuller picture.
            if (s.supportedInvocationReorderFeatures.rayTracingInvocationReorder &&
                device.supports_extension(VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME)) {
                supported_rhi_features.set(RHI::Feature::RayTracingInvocationReorder);
            }
        }

        /// The queue families the device offers beyond the graphics one, and which of them the backend can use.
        struct QueueProbe {
            optional<u32> graphics;
            optional<u32> dedicated_compute;
            optional<u32> dedicated_transfer;
            optional<u32> sparse;
            optional<u32> video_decode;
            optional<u32> video_encode;
            bool async_compute = false;
            bool async_transfer = false;
            bool sparse_binding = false;
            bool video_decode_queue = false;
            bool video_encode_queue = false;
        };

        [[nodiscard]] QueueProbe probe_queue_families(VulkanPhysicalDevice &device, VkSurfaceKHR primary_surface, const SupportedFeatures &s) {
            const auto probed_gfx_family = device.findGraphicsQueue(primary_surface);
            const auto probed_dedicated_compute_family = find_dedicated_queue_family(
                device,
                VK_QUEUE_COMPUTE_BIT,
                VK_QUEUE_GRAPHICS_BIT);
            auto probed_dedicated_transfer_family = find_dedicated_queue_family(
                device,
                VK_QUEUE_TRANSFER_BIT,
                VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
            if (!probed_dedicated_transfer_family.has_value()) {

                probed_dedicated_transfer_family = find_dedicated_queue_family(
                    device,
                    VK_QUEUE_TRANSFER_BIT,
                    VK_QUEUE_GRAPHICS_BIT);
            }
            const auto probed_sparse_family = device.find_sparse_binding_queue_family();
            const auto probed_video_decode_family = device.find_video_decode_queue_family();
            const auto probed_video_encode_family = device.find_video_encode_queue_family();
            const bool supports_async_compute_queue = probed_gfx_family.has_value() && probed_dedicated_compute_family.has_value() &&
                                                      *probed_dedicated_compute_family != *probed_gfx_family;
            const bool supports_async_transfer_queue = probed_gfx_family.has_value() && probed_dedicated_transfer_family.has_value() &&
                                                       *probed_dedicated_transfer_family != *probed_gfx_family;
            const bool supports_sparse_queue = s.supportedFeatures.features.sparseBinding && probed_sparse_family.has_value();
            const bool supports_video_decode_queue = device.supports_extension(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) &&
                                                     device.supports_extension(VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME) &&
                                                     probed_video_decode_family.has_value();
            const bool supports_video_encode_queue = device.supports_extension(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) &&
                                                     device.supports_extension(VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME) &&
                                                     probed_video_encode_family.has_value();
            return QueueProbe{
                .graphics = probed_gfx_family,
                .dedicated_compute = probed_dedicated_compute_family,
                .dedicated_transfer = probed_dedicated_transfer_family,
                .sparse = probed_sparse_family,
                .video_decode = probed_video_decode_family,
                .video_encode = probed_video_encode_family,
                .async_compute = supports_async_compute_queue,
                .async_transfer = supports_async_transfer_queue,
                .sparse_binding = supports_sparse_queue,
                .video_decode_queue = supports_video_decode_queue,
                .video_encode_queue = supports_video_encode_queue,
            };
        }

        void add_queue_features(RHI::FeatureSet &features, const QueueProbe &q) {
            if (q.async_compute) {
                features.set(RHI::Feature::AsyncCompute);
            }
            if (q.async_transfer) {
                features.set(RHI::Feature::AsyncTransfer);
            }
            if (q.sparse_binding) {
                features.set(RHI::Feature::SparseBinding);
            }
            if (q.video_decode_queue) {
                features.set(RHI::Feature::VideoDecodeQueue);
            }
            if (q.video_encode_queue) {
                features.set(RHI::Feature::VideoEncodeQueue);
            }
        }

        struct RequestedFeatures {
            RHI::FeatureSet required;
            RHI::FeatureSet optional;
        };

        /// What this device creation asks for: the application's request, what the backend needs, what it wants where available, and the
        /// dependencies that closes over.
        [[nodiscard]] RequestedFeatures request_rhi_features(const RendererCreateInfo &init, const QueueProbe &q) {
            RHI::FeatureSet required_rhi_features = init.features.required_rhi_features |
                                                    RHI::features_of({
                                                        RHI::Feature::TimelineSynchronization,
                                                        RHI::Feature::Synchronization2,
                                                        RHI::Feature::ShaderDrawParameters,
                                                    });
            RHI::FeatureSet optional_rhi_features = init.features.optional_rhi_features;
            // Wanted, but a device without it is served through render passes (see VulkanRenderPassCache).
            optional_rhi_features.set(RHI::Feature::DynamicRendering);
            if (init.features.raytracing) {
                optional_rhi_features.set(RHI::Feature::RayTracingPipeline)
                    .set(RHI::Feature::RayQuery)
                    .set(RHI::Feature::AccelerationStructures)
                    .set(RHI::Feature::BufferDeviceAddress)
                    .set(RHI::Feature::BindlessResources);

                // Both extensions declare VK_KHR_acceleration_structure as a hard dependency in the
                // Vulkan registry; requesting either one without acceleration structures also being
                // negotiated on produces an invalid device-extension combination that fails
                // vkCreateDevice outright (confirmed empirically: UiWorkbench, which doesn't request
                // raytracing, failed device creation while these were being requested unconditionally
                // below regardless of init.features.raytracing).
                optional_rhi_features.set(RHI::Feature::OpacityMicromap);
                optional_rhi_features.set(RHI::Feature::RayTracingInvocationReorder);
            }
            const auto close_ray_tracing_dependencies = [](RHI::FeatureSet &features) {
                if (features.has(RHI::Feature::RayQuery) || features.has(RHI::Feature::RayTracingPipeline)) {
                    features.set(RHI::Feature::AccelerationStructures);
                }
                if (features.has(RHI::Feature::AccelerationStructures)) {
                    features.set(RHI::Feature::BufferDeviceAddress);
                }
            };
            const auto close_bindless_dependencies = [](RHI::FeatureSet &features) {
                if (!features.has(RHI::Feature::BindlessResources) &&
                    !features.has(RHI::Feature::DescriptorIndexing) &&
                    !features.has(RHI::Feature::RuntimeDescriptorArrays) &&
                    !features.has(RHI::Feature::DescriptorBindingVariableCount) &&
                    !features.has(RHI::Feature::DescriptorBindingPartiallyBound) &&
                    !features.has(RHI::Feature::DescriptorBindingUpdateAfterBind) &&
                    !features.has(RHI::Feature::NonUniformResourceIndexing) &&
                    !features.has(RHI::Feature::SampledImageArrayNonUniformIndexing)) {
                    return;
                }
                features
                    .set(RHI::Feature::BindlessResources)
                    .set(RHI::Feature::DescriptorIndexing)
                    .set(RHI::Feature::RuntimeDescriptorArrays)
                    .set(RHI::Feature::DescriptorBindingVariableCount)
                    .set(RHI::Feature::DescriptorBindingPartiallyBound)
                    .set(RHI::Feature::DescriptorBindingUpdateAfterBind)
                    .set(RHI::Feature::NonUniformResourceIndexing)
                    .set(RHI::Feature::SampledImageArrayNonUniformIndexing);
            };
            // Descriptor indexing is asked for on every device (optional: one without it just does not get it). The UI draws
            // all of a frame's textures through one table when it is there, instead of one bind group per texture.
            optional_rhi_features.set(RHI::Feature::BindlessResources);
            optional_rhi_features.set(RHI::Feature::SubgroupOperations); // enabled when the device has it; nothing to turn on
            // Switches only (see enable_free_core_features): asked for everywhere so the renderer can use them where the device has them.
            optional_rhi_features.set(RHI::Feature::SamplerFilterMinMax);
            optional_rhi_features.set(RHI::Feature::ShaderFloat16);
            optional_rhi_features.set(RHI::Feature::PushDescriptors);
            optional_rhi_features.set(RHI::Feature::StorageImageExtendedFormats);
            close_ray_tracing_dependencies(required_rhi_features);
            close_ray_tracing_dependencies(optional_rhi_features);
            close_bindless_dependencies(required_rhi_features);
            close_bindless_dependencies(optional_rhi_features);
            if (q.async_compute) {
                optional_rhi_features.set(RHI::Feature::AsyncCompute);
            }
            if (q.async_transfer) {
                optional_rhi_features.set(RHI::Feature::AsyncTransfer);
            }
            if (q.sparse_binding) {
                optional_rhi_features.set(RHI::Feature::SparseBinding);
            }
            if (q.video_decode_queue) {
                optional_rhi_features.set(RHI::Feature::VideoDecodeQueue);
            }
            if (q.video_encode_queue) {
                optional_rhi_features.set(RHI::Feature::VideoEncodeQueue);
            }

            optional_rhi_features.set(RHI::Feature::PresentModeFifoLatestReady);
            optional_rhi_features.set(RHI::Feature::PresentId);
            optional_rhi_features.set(RHI::Feature::PresentWait);
            optional_rhi_features.set(RHI::Feature::PresentTiming);

            optional_rhi_features.set(RHI::Feature::RenderBundles);

            // Mesh/task shaders: used by the displacement mesh-shader geometry path (Renderer). Optional -- a
            // device without them negotiates the features away and the Renderer keeps the vertex path.
            optional_rhi_features.set(RHI::Feature::MeshShader);
            optional_rhi_features.set(RHI::Feature::TaskShader);

            optional_rhi_features.set(RHI::Feature::DepthBoundsTest);
            optional_rhi_features.set(RHI::Feature::TimestampQueries);
            optional_rhi_features.set(RHI::Feature::Multiview);

            optional_rhi_features.set(RHI::Feature::ConservativeRasterization);

            optional_rhi_features.set(RHI::Feature::SampleLocations);

            optional_rhi_features.set(RHI::Feature::VariableRateShading);
            optional_rhi_features.set(RHI::Feature::PipelineFragmentShadingRate);
            optional_rhi_features.set(RHI::Feature::AttachmentFragmentShadingRate);

            // OpacityMicromap and RayTracingInvocationReorder are requested inside the
            // `if (init.features.raytracing)` block above instead of here -- both extensions hard-depend
            // on VK_KHR_acceleration_structure, and requesting them independent of raytracing being
            // negotiated on produced an invalid device-extension combination (empirically confirmed via
            // vkCreateDevice failing on UiWorkbench, which doesn't request raytracing).

            optional_rhi_features.set(RHI::Feature::SwapchainMaintenance);
    #if defined(_WIN32)

            optional_rhi_features.set(RHI::Feature::ExternalMemory)
                .set(RHI::Feature::ExternalMemoryWin32)
                .set(RHI::Feature::ExternalSemaphore)
                .set(RHI::Feature::ExternalSemaphoreWin32);

            optional_rhi_features.set(RHI::Feature::FullScreenExclusive);
    #endif

            // The features that make rendering simpler, common work faster or are the better paradigm are wanted (RHI::wanted_features, which says
            // why each is there): each turns on where the device has it and is reported unavailable where it does not, as dynamic rendering does.
            // Not everything the device can do: ray tracing, mesh shading, video and the like are only asked for by an application that wants them.
            optional_rhi_features |= RHI::wanted_features();
            return {required_rhi_features, optional_rhi_features};
        }

        /// The frames in flight the device is created for: the request, kept inside what the backend allows.
        [[nodiscard]] u32 resolve_max_frames_in_flight(const RendererCreateInfo &init) {
            u32 max_frames_in_flight = DEFAULT_FRAMES_IN_FLIGHT;
            if (auto resolution = resolve_frames_in_flight(init.features.desired_frames_in_flight, DEFAULT_FRAMES_IN_FLIGHT, 0)) {
                max_frames_in_flight = resolution->resolved;
                TracyPlot("frames_in_flight.requested", static_cast<i64>(resolution->requested));
                TracyPlot("frames_in_flight.lower_bound", static_cast<i64>(resolution->lower_bound));
                TracyPlot("frames_in_flight.resolved", static_cast<i64>(resolution->resolved));
                if (resolution->adjustment != FramesInFlightResolution::Adjustment::Accepted) {
                    const bool raised = resolution->adjustment == FramesInFlightResolution::Adjustment::RaisedToLower;
                    TracyMessageL(raised ? "frames-in-flight request raised to lower bound"
                                         : "frames-in-flight request reduced to upper bound");
                    Foundation::log_info("Frames in flight: requested {} {} to {} (lower_bound={}, upper_bound={}).",
                                         resolution->requested,
                                         raised ? "raised" : "reduced",
                                         resolution->resolved,
                                         resolution->lower_bound,
                                         resolution->upper_bound);
                }
            } else {

                TracyMessageLC("invalid frames-in-flight bounds -- falling back to default", tracy::Color::Red);
                Foundation::log_warn("Frames in flight: {} -- falling back to default ({}).",
                                     resolution.error(),
                                     DEFAULT_FRAMES_IN_FLIGHT);
                max_frames_in_flight = DEFAULT_FRAMES_IN_FLIGHT;
            }
            return max_frames_in_flight;
        }

        struct EnabledFeatures {
            bool dynamic_rendering = false;
            bool mesh_shader = false;
            bool task_shader = false;
            bool acceleration_structures = false;
            bool ray_tracing_pipeline = false;
            bool ray_query = false;
            bool bindless_descriptor_heap = false;
            bool present_mode_fifo_latest_ready = false;
            bool swapchain_maintenance1 = false;
            bool conservative_rasterization = false;
            bool sample_locations = false;
            bool pipeline_fragment_shading_rate = false;
            bool primitive_fragment_shading_rate = false;
            bool attachment_fragment_shading_rate = false;
            bool fragment_shading_rate = false;
            bool opacity_micromap = false;
            bool ray_tracing_invocation_reorder = false;
            bool external_memory_win32 = false;
            bool external_semaphore_win32 = false;
            bool full_screen_exclusive = false;
            bool extended_dynamic_state_ext = false;
            bool extended_dynamic_state2_ext = false;
        };

        /// Which of the features that need device extensions or feature structs ended up enabled by negotiation.
        [[nodiscard]] EnabledFeatures resolve_enabled_features(const RHI::FeatureSet &enabled_rhi_features, const VulkanPhysicalDevice &device,
                                                               const SupportedFeatures &s) {
            EnabledFeatures e;
            e.dynamic_rendering = enabled_rhi_features.has(RHI::Feature::DynamicRendering);
            e.mesh_shader = enabled_rhi_features.has(RHI::Feature::MeshShader);
            e.task_shader = enabled_rhi_features.has(RHI::Feature::TaskShader);
            e.acceleration_structures = enabled_rhi_features.has(RHI::Feature::AccelerationStructures);
            e.ray_tracing_pipeline = enabled_rhi_features.has(RHI::Feature::RayTracingPipeline);
            e.ray_query = enabled_rhi_features.has(RHI::Feature::RayQuery);
            e.bindless_descriptor_heap = enabled_rhi_features.has(RHI::Feature::BindlessResources);
            e.present_mode_fifo_latest_ready = enabled_rhi_features.has(RHI::Feature::PresentModeFifoLatestReady);
            e.swapchain_maintenance1 = enabled_rhi_features.has(RHI::Feature::SwapchainMaintenance);
            e.conservative_rasterization = enabled_rhi_features.has(RHI::Feature::ConservativeRasterization);
            e.sample_locations = enabled_rhi_features.has(RHI::Feature::SampleLocations);
            e.pipeline_fragment_shading_rate =
                enabled_rhi_features.has(RHI::Feature::PipelineFragmentShadingRate);
            e.primitive_fragment_shading_rate =
                enabled_rhi_features.has(RHI::Feature::PrimitiveFragmentShadingRate);
            e.attachment_fragment_shading_rate =
                enabled_rhi_features.has(RHI::Feature::AttachmentFragmentShadingRate);
            e.fragment_shading_rate =
                e.pipeline_fragment_shading_rate || e.primitive_fragment_shading_rate ||
                e.attachment_fragment_shading_rate;
            e.opacity_micromap = enabled_rhi_features.has(RHI::Feature::OpacityMicromap);
            e.ray_tracing_invocation_reorder =
                enabled_rhi_features.has(RHI::Feature::RayTracingInvocationReorder);
    #if defined(_WIN32)
            e.external_memory_win32 = enabled_rhi_features.has(RHI::Feature::ExternalMemoryWin32);
            e.external_semaphore_win32 = enabled_rhi_features.has(RHI::Feature::ExternalSemaphoreWin32);
            e.full_screen_exclusive = enabled_rhi_features.has(RHI::Feature::FullScreenExclusive);
    #endif

            // Below 1.3 the extended dynamic state commands (`vkCmdSetCullMode`, ...) are only there through their extensions; turn them on where the
            // device has them so those wrappers keep working, and leave them off (null entry points) where it does not.
            e.extended_dynamic_state_ext =
                !s.core13 && device.supports_extension(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME) &&
                s.supportedExtendedDynamicState.extendedDynamicState == VK_TRUE;
            e.extended_dynamic_state2_ext =
                !s.core13 && device.supports_extension(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME) &&
                s.supportedExtendedDynamicState2.extendedDynamicState2 == VK_TRUE;
            return e;
        }

        /// Which present-timing family to enable, from what was negotiated and what the device offers. The v1 and v2 families are never mixed.
        [[nodiscard]] VulkanBackend::PresentTimingEnabled resolve_present_timing(const RHI::FeatureSet &enabled_rhi_features,
                                                                               const VulkanBackend::PresentTimingSupport &support) {
            // Present ids/waits/timing: prefer the "2" family (required by VK_EXT_present_timing), fall back to v1.
            const bool want_present_id = enabled_rhi_features.has(RHI::Feature::PresentId);
            const bool want_present_wait = enabled_rhi_features.has(RHI::Feature::PresentWait);
            const bool enable_present_timing = enabled_rhi_features.has(RHI::Feature::PresentTiming);
            // One family or the other, never mixed: present_wait (v1) requires present_id (v1), and present_timing
            // requires present_id2. With the "2" family available it is used for everything; otherwise v1.
            const bool use_family2 = (want_present_id || want_present_wait || enable_present_timing) &&
                                     support.present_id2;
            const bool enable_present_id2 = use_family2;
            const bool enable_present_wait2 = use_family2 && want_present_wait && support.present_wait2;
            const bool enable_present_id1 = !use_family2 && (want_present_id || want_present_wait) &&
                                            support.present_id;
            const bool enable_present_wait1 = enable_present_id1 && want_present_wait && support.present_wait;
            return VulkanBackend::PresentTimingEnabled{
                .present_id_version = enable_present_id2 ? 2u : (enable_present_id1 ? 1u : 0u),
                .present_wait_version = enable_present_wait2 ? 2u : (enable_present_wait1 ? 1u : 0u),
                .present_timing = enable_present_timing && enable_present_id2,
                .present_at_absolute_time = enable_present_timing && support.present_at_absolute_time,
                .present_at_relative_time = enable_present_timing && support.present_at_relative_time,
            };
        }

        /// Switches on every core 1.1 - 1.4 feature the device has that costs nothing to have on: none of them changes what an existing shader or
        /// command does, each only allows something (a wider storage type, a cheaper query, a new command, an optimization hint). They are on
        /// wherever the device reports them, so shaders and the renderer can use them without a negotiation step of their own.
        ///
        /// Left off on purpose, because each costs something: robustBufferAccess and robustImageAccess (bounds checks on every access),
        /// shaderZeroInitializeWorkgroupMemory (clears shared memory at the start of every workgroup) and pipelineRobustness / pipelineProtectedAccess
        /// (only matter for untrusted or protected content).
        ///
        /// @return How many features were switched on.
        u32 enable_free_core_features(const SupportedFeatures &s, VkPhysicalDeviceVulkan11Features &f11, VkPhysicalDeviceVulkan12Features &f12,
                                      VkPhysicalDeviceVulkan13Features &f13, VkPhysicalDeviceVulkan14Features &f14) {
            u32 enabled = 0;
            const auto take = [&enabled](VkBool32 &destination, VkBool32 supported) {
                if (supported == VK_TRUE && destination != VK_TRUE) {
                    destination = VK_TRUE;
                    ++enabled;
                }
            };
            const VkPhysicalDeviceVulkan11Features &s11 = s.supportedFeatures11;
            take(f11.storageBuffer16BitAccess, s11.storageBuffer16BitAccess);
            take(f11.uniformAndStorageBuffer16BitAccess, s11.uniformAndStorageBuffer16BitAccess);
            take(f11.storagePushConstant16, s11.storagePushConstant16);
            take(f11.variablePointersStorageBuffer, s11.variablePointersStorageBuffer);
            take(f11.variablePointers, s11.variablePointers);

            const VkPhysicalDeviceVulkan12Features &s12 = s.supportedFeatures12;
            take(f12.samplerMirrorClampToEdge, s12.samplerMirrorClampToEdge);
            take(f12.drawIndirectCount, s12.drawIndirectCount);
            take(f12.storageBuffer8BitAccess, s12.storageBuffer8BitAccess);
            take(f12.uniformAndStorageBuffer8BitAccess, s12.uniformAndStorageBuffer8BitAccess);
            take(f12.storagePushConstant8, s12.storagePushConstant8);
            take(f12.shaderBufferInt64Atomics, s12.shaderBufferInt64Atomics);
            take(f12.shaderSharedInt64Atomics, s12.shaderSharedInt64Atomics);
            take(f12.shaderFloat16, s12.shaderFloat16);
            take(f12.shaderInt8, s12.shaderInt8);
            take(f12.hostQueryReset, s12.hostQueryReset);
            take(f12.scalarBlockLayout, s12.scalarBlockLayout);
            take(f12.uniformBufferStandardLayout, s12.uniformBufferStandardLayout);
            take(f12.shaderSubgroupExtendedTypes, s12.shaderSubgroupExtendedTypes);
            take(f12.vulkanMemoryModel, s12.vulkanMemoryModel);
            take(f12.vulkanMemoryModelDeviceScope, s12.vulkanMemoryModelDeviceScope);
            take(f12.vulkanMemoryModelAvailabilityVisibilityChains, s12.vulkanMemoryModelAvailabilityVisibilityChains);
            take(f12.shaderOutputViewportIndex, s12.shaderOutputViewportIndex);
            take(f12.shaderOutputLayer, s12.shaderOutputLayer);
            take(f12.subgroupBroadcastDynamicId, s12.subgroupBroadcastDynamicId);
            take(f12.samplerFilterMinmax, s12.samplerFilterMinmax);
            take(f12.imagelessFramebuffer, s12.imagelessFramebuffer);

            if (s.core13) {
                const VkPhysicalDeviceVulkan13Features &s13 = s.supportedFeatures13;
                take(f13.maintenance4, s13.maintenance4);
                take(f13.shaderDemoteToHelperInvocation, s13.shaderDemoteToHelperInvocation);
                take(f13.shaderTerminateInvocation, s13.shaderTerminateInvocation);
                take(f13.subgroupSizeControl, s13.subgroupSizeControl);
                take(f13.computeFullSubgroups, s13.computeFullSubgroups);
                take(f13.pipelineCreationCacheControl, s13.pipelineCreationCacheControl);
                take(f13.privateData, s13.privateData);
                take(f13.shaderIntegerDotProduct, s13.shaderIntegerDotProduct);
                take(f13.inlineUniformBlock, s13.inlineUniformBlock);
                take(f13.descriptorBindingInlineUniformBlockUpdateAfterBind, s13.descriptorBindingInlineUniformBlockUpdateAfterBind);
                take(f13.textureCompressionASTC_HDR, s13.textureCompressionASTC_HDR);
            }
            if (s.core14) {
                const VkPhysicalDeviceVulkan14Features &s14 = s.supportedFeatures14;
                take(f14.globalPriorityQuery, s14.globalPriorityQuery);
                take(f14.shaderSubgroupRotate, s14.shaderSubgroupRotate);
                take(f14.shaderSubgroupRotateClustered, s14.shaderSubgroupRotateClustered);
                take(f14.shaderFloatControls2, s14.shaderFloatControls2);
                take(f14.shaderExpectAssume, s14.shaderExpectAssume);
                take(f14.maintenance5, s14.maintenance5);
                take(f14.maintenance6, s14.maintenance6);
                take(f14.pushDescriptor, s14.pushDescriptor);
                take(f14.dynamicRenderingLocalRead, s14.dynamicRenderingLocalRead);
                take(f14.indexTypeUint8, s14.indexTypeUint8);
                take(f14.vertexAttributeInstanceRateDivisor, s14.vertexAttributeInstanceRateDivisor);
                take(f14.vertexAttributeInstanceRateZeroDivisor, s14.vertexAttributeInstanceRateZeroDivisor);
                take(f14.hostImageCopy, s14.hostImageCopy);
            }
            return enabled;
        }

        /// The device-creation feature chain: one struct per enabled feature, linked by address, so like `SupportedFeatures` it is neither
        /// copyable nor movable. `features` is the head of the chain handed to `vkCreateDevice`.
        struct EnabledFeatureChain {
            VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR presentModeFifoLatestReadyFeatures{};
            VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures{};
            VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures{};
            VkPhysicalDevicePresentId2FeaturesKHR presentId2Features{};
            VkPhysicalDevicePresentWait2FeaturesKHR presentWait2Features{};
            VkPhysicalDevicePresentTimingFeaturesEXT presentTimingFeatures{};
            VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR swapchainMaintenance1Features{};
            VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{};
            VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingPipelineFeatures{};
            VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures{};
            VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures{};
            VkPhysicalDeviceFragmentShadingRateFeaturesKHR fragmentShadingRateFeatures{};
            VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT invocationReorderFeatures{};
            VkPhysicalDeviceOpacityMicromapFeaturesEXT opacityMicromapFeatures{};
            VkPhysicalDeviceVulkan14Features features14{};
            VkPhysicalDeviceVulkan13Features features13{};
            VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRenderingKhr{};
            VkPhysicalDeviceSynchronization2FeaturesKHR synchronization2Khr{};
            VkPhysicalDeviceExtendedDynamicStateFeaturesEXT extendedDynamicState{};
            VkPhysicalDeviceExtendedDynamicState2FeaturesEXT extendedDynamicState2{};
            VkPhysicalDeviceVulkan12Features features12{};
            VkPhysicalDeviceVulkan11Features features11{};
            VkPhysicalDeviceFeatures2 features{};
            VkPhysicalDeviceFaultFeaturesEXT device_fault_features{};
            VkPhysicalDeviceMemoryPriorityFeaturesEXT memory_priority_features{};
            VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable_memory_features{};
            /// How many cost-free core features `enable_free_core_features` switched on.
            u32 free_core_features_enabled = 0;

            EnabledFeatureChain(const EnabledFeatureChain &) = delete;
            EnabledFeatureChain &operator=(const EnabledFeatureChain &) = delete;

            EnabledFeatureChain(const VulkanPhysicalDevice &device, const SupportedFeatures &s, const EnabledFeatures &e,
                                const VulkanBackend::PresentTimingEnabled &present_timing_enabled, const RHI::FeatureSet &enabled_rhi_features) {
                presentModeFifoLatestReadyFeatures = VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_MODE_FIFO_LATEST_READY_FEATURES_KHR,
                    .pNext = nullptr,
                    .presentModeFifoLatestReady = e.present_mode_fifo_latest_ready ? VK_TRUE : VK_FALSE,
                };
                void *feature_chain_tail = e.present_mode_fifo_latest_ready
                                               ? static_cast<void *>(&presentModeFifoLatestReadyFeatures)
                                               : nullptr;
                presentIdFeatures = VkPhysicalDevicePresentIdFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .presentId = VK_TRUE,
                };
                if (present_timing_enabled.present_id_version == 1) {
                    feature_chain_tail = &presentIdFeatures;
                }
                presentWaitFeatures = VkPhysicalDevicePresentWaitFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .presentWait = VK_TRUE,
                };
                if (present_timing_enabled.present_wait_version == 1) {
                    feature_chain_tail = &presentWaitFeatures;
                }
                presentId2Features = VkPhysicalDevicePresentId2FeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .presentId2 = VK_TRUE,
                };
                if (present_timing_enabled.present_id_version == 2) {
                    feature_chain_tail = &presentId2Features;
                }
                presentWait2Features = VkPhysicalDevicePresentWait2FeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .presentWait2 = VK_TRUE,
                };
                if (present_timing_enabled.present_wait_version == 2) {
                    feature_chain_tail = &presentWait2Features;
                }
                presentTimingFeatures = VkPhysicalDevicePresentTimingFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT,
                    .pNext = feature_chain_tail,
                    .presentTiming = VK_TRUE,
                    .presentAtAbsoluteTime = present_timing_enabled.present_at_absolute_time ? VK_TRUE : VK_FALSE,
                    .presentAtRelativeTime = present_timing_enabled.present_at_relative_time ? VK_TRUE : VK_FALSE,
                };
                if (present_timing_enabled.present_timing) {
                    feature_chain_tail = &presentTimingFeatures;
                }
                const bool enable_any_present_timing_feature = present_timing_enabled.present_id_version != 0 ||
                                                               present_timing_enabled.present_wait_version != 0 ||
                                                               present_timing_enabled.present_timing;
                swapchainMaintenance1Features = VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .swapchainMaintenance1 = e.swapchain_maintenance1 ? VK_TRUE : VK_FALSE,
                };
                if (e.swapchain_maintenance1) {
                    feature_chain_tail = &swapchainMaintenance1Features;
                }
                rayQueryFeatures = VkPhysicalDeviceRayQueryFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .rayQuery = e.ray_query ? VK_TRUE : VK_FALSE,
                };
                if (e.ray_query) {
                    feature_chain_tail = &rayQueryFeatures;
                }
                rayTracingPipelineFeatures = VkPhysicalDeviceRayTracingPipelineFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .rayTracingPipeline = e.ray_tracing_pipeline ? VK_TRUE : VK_FALSE,
                };
                if (e.ray_tracing_pipeline) {
                    feature_chain_tail = &rayTracingPipelineFeatures;
                }
                accelerationStructureFeatures = VkPhysicalDeviceAccelerationStructureFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
                    .pNext = feature_chain_tail,
                    .accelerationStructure = e.acceleration_structures ? VK_TRUE : VK_FALSE,
                };
                if (e.acceleration_structures) {
                    feature_chain_tail = &accelerationStructureFeatures;
                }
                meshFeatures = VkPhysicalDeviceMeshShaderFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
                    .pNext = feature_chain_tail,
                    .taskShader = e.task_shader ? VK_TRUE : VK_FALSE,
                    .meshShader = e.mesh_shader ? VK_TRUE : VK_FALSE,
                };
                fragmentShadingRateFeatures = VkPhysicalDeviceFragmentShadingRateFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR,
                    .pNext = &meshFeatures,
                    .pipelineFragmentShadingRate = e.pipeline_fragment_shading_rate ? VK_TRUE : VK_FALSE,
                    .primitiveFragmentShadingRate = e.primitive_fragment_shading_rate ? VK_TRUE : VK_FALSE,
                    .attachmentFragmentShadingRate = e.attachment_fragment_shading_rate ? VK_TRUE : VK_FALSE,
                };
                invocationReorderFeatures = VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_EXT,
                    .pNext = &fragmentShadingRateFeatures,
                    .rayTracingInvocationReorder = e.ray_tracing_invocation_reorder ? VK_TRUE : VK_FALSE,
                };
                opacityMicromapFeatures = VkPhysicalDeviceOpacityMicromapFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT,
                    .pNext = &invocationReorderFeatures,
                    .micromap = e.opacity_micromap ? VK_TRUE : VK_FALSE,
                };

                // The part of the chain that does not depend on the Vulkan version: everything the optional features above filled in.
                void *enabled_chain = (e.mesh_shader || e.acceleration_structures || e.ray_tracing_pipeline ||
                                       e.ray_query || e.swapchain_maintenance1 ||
                                       e.present_mode_fifo_latest_ready || e.fragment_shading_rate ||
                                       e.opacity_micromap || e.ray_tracing_invocation_reorder ||
                                       enable_any_present_timing_feature)
                                          ? static_cast<void *>(&opacityMicromapFeatures)
                                          : nullptr;
                features14 = VkPhysicalDeviceVulkan14Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
                features13 = VkPhysicalDeviceVulkan13Features{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                    .synchronization2 = VK_TRUE,
                    .dynamicRendering = e.dynamic_rendering ? VK_TRUE : VK_FALSE,
                };
                dynamicRenderingKhr = VkPhysicalDeviceDynamicRenderingFeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR,
                    .dynamicRendering = VK_TRUE,
                };
                synchronization2Khr = VkPhysicalDeviceSynchronization2FeaturesKHR{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR,
                    .synchronization2 = VK_TRUE,
                };
                extendedDynamicState = VkPhysicalDeviceExtendedDynamicStateFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,
                    .extendedDynamicState = VK_TRUE,
                };
                extendedDynamicState2 = VkPhysicalDeviceExtendedDynamicState2FeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT,
                    .extendedDynamicState2 = VK_TRUE,
                };
                if (s.core14) {
                    features14.pNext = enabled_chain;
                    enabled_chain = &features14;
                }
                if (s.core13) {
                    features13.pNext = enabled_chain;
                    enabled_chain = &features13;
                } else {
                    if (e.dynamic_rendering) {
                        dynamicRenderingKhr.pNext = enabled_chain;
                        enabled_chain = &dynamicRenderingKhr;
                    }
                    synchronization2Khr.pNext = enabled_chain;
                    enabled_chain = &synchronization2Khr;
                    if (e.extended_dynamic_state_ext) {
                        extendedDynamicState.pNext = enabled_chain;
                        enabled_chain = &extendedDynamicState;
                    }
                    if (e.extended_dynamic_state2_ext) {
                        extendedDynamicState2.pNext = enabled_chain;
                        enabled_chain = &extendedDynamicState2;
                    }
                }
                features12 = VkPhysicalDeviceVulkan12Features{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                    .pNext = enabled_chain,
                    .descriptorIndexing = e.bindless_descriptor_heap ? VK_TRUE : VK_FALSE,
                    .shaderSampledImageArrayNonUniformIndexing = e.bindless_descriptor_heap ? VK_TRUE : VK_FALSE,
                    .descriptorBindingSampledImageUpdateAfterBind = e.bindless_descriptor_heap ? VK_TRUE : VK_FALSE,
                    .descriptorBindingPartiallyBound = e.bindless_descriptor_heap ? VK_TRUE : VK_FALSE,
                    .descriptorBindingVariableDescriptorCount = e.bindless_descriptor_heap ? VK_TRUE : VK_FALSE,
                    .runtimeDescriptorArray = e.bindless_descriptor_heap ? VK_TRUE : VK_FALSE,
                    // The depth-only attachment layouts the renderer keeps depth images in (DEPTH_ATTACHMENT_OPTIMAL) are only valid with this, so it
                    // is switched on wherever the device has it, whether or not anything asked.
                    .separateDepthStencilLayouts = s.supportedFeatures12.separateDepthStencilLayouts,
                    .timelineSemaphore = VK_TRUE,
                    .bufferDeviceAddress = VK_TRUE,
                };
                features11 = VkPhysicalDeviceVulkan11Features{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                    .pNext = &features12,
                    // Free to switch on and needed by anything that sets a view mask (VR); a view mask without it is invalid usage.
                    .multiview = s.supportedFeatures11.multiview,
                    .shaderDrawParameters = VK_TRUE,
                };
                free_core_features_enabled = enable_free_core_features(s, features11, features12, features13, features14);
                features = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &features11};

                // Sampler anisotropy and BC compression have always been switched on where the device has them, whether or not they were asked for.
                if (s.supportedFeatures.features.samplerAnisotropy) {
                    features.features.samplerAnisotropy = VK_TRUE;
                }
                if (s.supportedFeatures.features.textureCompressionBC) {
                    features.features.textureCompressionBC = VK_TRUE;
                }
                for (const CoreFeatureMapping &mapping : kCoreDeviceFeatures) {
                    if (enabled_rhi_features.has(mapping.feature)) {
                        features.features.*(mapping.member) = VK_TRUE;
                    }
                }
                const auto enable_if = [&](RHI::Feature feature, VkBool32 &field) {
                    if (enabled_rhi_features.has(feature)) {
                        field = VK_TRUE;
                    }
                };
                enable_if(RHI::Feature::HostQueryReset, features12.hostQueryReset);
                enable_if(RHI::Feature::DrawIndirectCount, features12.drawIndirectCount);
            }

            /// What came out of `add_memory_and_fault_extensions`.
            struct OptionalExtensions {
                u32 vma_extension_flags = 0;
                bool memory_budget_enabled = false;
                bool device_fault_enabled = false;
                bool pageable_memory_enabled = false;
            };

            /// Adds the memory-budget, memory-priority and device-fault extensions the device has (the last two only when their feature is
            /// really implemented), chaining the feature structs of the ones that need one.
            OptionalExtensions add_memory_and_fault_extensions(const VulkanPhysicalDevice &device, vector<const char *> &extensions) {
                OptionalExtensions out;
                out.vma_extension_flags = 0;
                out.memory_budget_enabled = false;
                out.device_fault_enabled = false;
                if (device.supports_extension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
                    extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
                    out.vma_extension_flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
                    out.memory_budget_enabled = true;
                }
                // Device fault: after a VK_ERROR_DEVICE_LOST, vkGetDeviceFaultInfoEXT says what the GPU faulted on (a description, the faulting
                // addresses and how they were accessed) where the loss would otherwise be just a result code. The feature is queried before it is
                // enabled, because a driver can list the extension without implementing it; where it is missing the engine behaves as before.
                device_fault_features = VkPhysicalDeviceFaultFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT,
                    .deviceFault = VK_TRUE,
                    .deviceFaultVendorBinary = VK_FALSE,
                };
                if (device.supports_extension(VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
                    VkPhysicalDeviceFaultFeaturesEXT queried_fault{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
                    VkPhysicalDeviceFeatures2 query_fault{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &queried_fault};
                    vkGetPhysicalDeviceFeatures2(device.vk_handle(), &query_fault);
                    if (queried_fault.deviceFault == VK_TRUE) {
                        extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
                        device_fault_features.pNext = features.pNext;
                        features.pNext = &device_fault_features;
                        out.device_fault_enabled = true;
                    }
                }
                memory_priority_features = VkPhysicalDeviceMemoryPriorityFeaturesEXT{
                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT,
                    .memoryPriority = VK_TRUE,
                };
                if (device.supports_extension(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME)) {
                    VkPhysicalDeviceMemoryPriorityFeaturesEXT queried{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
                    VkPhysicalDeviceFeatures2 query{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &queried};
                    vkGetPhysicalDeviceFeatures2(device.vk_handle(), &query);
                    if (queried.memoryPriority == VK_TRUE) {
                        extensions.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
                        memory_priority_features.pNext = features.pNext;
                        features.pNext = &memory_priority_features;
                        out.vma_extension_flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT;
                        // Pageable device-local memory builds on priorities: with it the driver may move a low-priority allocation to system memory when
                        // another process needs VRAM, instead of failing that process's allocation, and moves it back when there is room. Nothing to do
                        // afterwards; the priorities set by the allocator are what it acts on.
                        if (device.supports_extension(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME)) {
                            VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT queried_pageable{
                                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
                            VkPhysicalDeviceFeatures2 query_pageable{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &queried_pageable};
                            vkGetPhysicalDeviceFeatures2(device.vk_handle(), &query_pageable);
                            if (queried_pageable.pageableDeviceLocalMemory == VK_TRUE) {
                                extensions.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
                                pageable_memory_features = VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT{
                                    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT,
                                    .pageableDeviceLocalMemory = VK_TRUE,
                                };
                                pageable_memory_features.pNext = features.pNext;
                                features.pNext = &pageable_memory_features;
                                out.pageable_memory_enabled = true;
                            }
                        }
                    }
                }
                return out;
            }
        };

        struct QueueFamilies {
            optional<u32> graphics;
            optional<u32> present;
            optional<u32> compute;
            optional<u32> transfer;
            optional<u32> sparse;
            optional<u32> video_decode;
            optional<u32> video_encode;
        };

        /// The queue families the device is created with: the graphics and present ones, plus each optional one that was negotiated.
        [[nodiscard]] QueueFamilies select_queue_families(VulkanPhysicalDevice &device, VkSurfaceKHR primary_surface, const QueueProbe &q,
                                                          const RHI::FeatureSet &enabled_rhi_features) {
            auto gfx_family = device.findGraphicsQueue(primary_surface);
            auto present_family = device.find_present_queue_family(primary_surface);
            optional<u32> compute_family = enabled_rhi_features.has(RHI::Feature::AsyncCompute)
                                               ? q.dedicated_compute
                                               : optional<u32>{};
            optional<u32> transfer_family = enabled_rhi_features.has(RHI::Feature::AsyncTransfer)
                                                ? q.dedicated_transfer
                                                : optional<u32>{};
            optional<u32> sparse_family = enabled_rhi_features.has(RHI::Feature::SparseBinding)
                                              ? q.sparse
                                              : optional<u32>{};
            optional<u32> video_decode_family = enabled_rhi_features.has(RHI::Feature::VideoDecodeQueue)
                                                    ? q.video_decode
                                                    : optional<u32>{};
            optional<u32> video_encode_family = enabled_rhi_features.has(RHI::Feature::VideoEncodeQueue)
                                                    ? q.video_encode
                                                    : optional<u32>{};
            if (compute_family.has_value() && transfer_family.has_value() && *compute_family == *transfer_family) {

                transfer_family.reset();
            }
            return QueueFamilies{gfx_family, present_family, compute_family, transfer_family, sparse_family, video_decode_family, video_encode_family};
        }

        /// The device extensions to request, from what was enabled; sets `hdr_metadata_enabled` when VK_EXT_hdr_metadata is among them.
        [[nodiscard]] vector<const char *> collect_device_extensions(const VulkanPhysicalDevice &device, const SupportedFeatures &s, const EnabledFeatures &e,
                                                                     const VulkanBackend::PresentTimingEnabled &present_timing_enabled,
                                                                     const QueueFamilies &families, bool &hdr_metadata_enabled, bool presenting) {
            hdr_metadata_enabled = false;
            // The swapchain extension needs the surface extension of the instance, which a headless instance does not have: and has no use for it.
            vector<const char *> extensions;
            if (presenting) {
                extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
            }
            // Older drivers have only the EXT flavour of calibrated timestamps (or none); asking for one that is absent would fail vkCreateDevice.
            if (device.supports_extension(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
                extensions.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
            }
            // What 1.3 made core is requested as the extension it came from on a device that runs below it.
            if (!s.core13) {
                if (e.dynamic_rendering) {
                    extensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
                }
                extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
                if (e.extended_dynamic_state_ext) {
                    extensions.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
                }
                if (e.extended_dynamic_state2_ext) {
                    extensions.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
                }
            }
            if (e.mesh_shader) {
                extensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
            }
            if (e.acceleration_structures) {
                extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
                extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
            }
            if (e.ray_tracing_pipeline) {
                extensions.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
            }
            if (e.ray_query) {
                extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
            }
            if (e.present_mode_fifo_latest_ready) {
                extensions.push_back(VK_KHR_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME);
            }
            if (present_timing_enabled.present_id_version == 2) {
                extensions.push_back(VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
            } else if (present_timing_enabled.present_id_version == 1) {
                extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
            }
            if (present_timing_enabled.present_wait_version == 2) {
                extensions.push_back(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME);
            } else if (present_timing_enabled.present_wait_version == 1) {
                extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
            }
            if (present_timing_enabled.present_timing) {
                extensions.push_back(VK_EXT_PRESENT_TIMING_EXTENSION_NAME);
            }
            if (e.swapchain_maintenance1) {

                extensions.push_back(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            }
            if (e.fragment_shading_rate) {
                extensions.push_back(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
            }
            if (e.opacity_micromap) {
                extensions.push_back(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
            }
            if (e.ray_tracing_invocation_reorder) {
                extensions.push_back(VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME);
            }
            if (e.conservative_rasterization) {
                extensions.push_back(VK_EXT_CONSERVATIVE_RASTERIZATION_EXTENSION_NAME);
            }
            if (e.sample_locations) {
                extensions.push_back(VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME);
            }
    #if defined(_WIN32)
            if (e.external_memory_win32) {
                extensions.push_back("VK_KHR_external_memory_win32");
            }
            if (e.external_semaphore_win32) {
                extensions.push_back("VK_KHR_external_semaphore_win32");
            }
            if (e.full_screen_exclusive) {
                extensions.push_back("VK_EXT_full_screen_exclusive");
            }
    #endif
            if (families.video_decode.has_value() || families.video_encode.has_value()) {
                extensions.push_back(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
            }
            if (families.video_decode.has_value()) {
                extensions.push_back(VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME);
            }
            if (families.video_encode.has_value()) {
                extensions.push_back(VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME);
            }

            if (presenting && device.supports_extension(VK_EXT_HDR_METADATA_EXTENSION_NAME)) {
                extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
                hdr_metadata_enabled = true;
            }

            if (device.supports_extension(PORTABILITY_SUBSET_EXTENSION_NAME)) {
                extensions.push_back(PORTABILITY_SUBSET_EXTENSION_NAME);
            }
            return extensions;
        }

    } // namespace

    /// Performs the create device operation for `Vulkan` using the supplied arguments.
    ///
    /// @param init `init` value used by the operation.
    /// @param primary_surface Surface used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::InitializationFailed`, `GraphicsBackendErrorCode::Unsupported`.
    RendererResult VulkanBackend::createDevice(const RendererCreateInfo &init, VkSurfaceKHR primary_surface) {
        ZoneScopedN("VulkanBackend::createDevice");
        (void)init;

        const SupportedFeatures supported{physicalDevice, api_version_};
        if (auto required = check_required_device_features(supported, api_version_); !required) {
            return required;
        }

        RHI::FeatureSet supported_rhi_features = supported_core_rhi_features(physicalDevice, supported);
        add_shading_rate_features(supported_rhi_features, supported);
        add_bindless_features(supported_rhi_features, supported);
        add_mesh_and_ray_tracing_features(supported_rhi_features, physicalDevice, supported);
        // Everything to do with presenting needs a swapchain, which a headless device does not have (and may not even have the extension of).
        if (primary_surface != VK_NULL_HANDLE) {
            add_presentation_features(supported_rhi_features, physicalDevice, supported, surface_capabilities2_enabled_, surface_maintenance1_enabled_,
                                      present_timing_support_);
        } else {
            present_timing_support_ = {};
        }
        add_extension_features(supported_rhi_features, physicalDevice, supported, surface_capabilities2_enabled_);
        const QueueProbe queue_probe = probe_queue_families(physicalDevice, primary_surface, supported);
        add_queue_features(supported_rhi_features, queue_probe);

        const RequestedFeatures requested = request_rhi_features(init, queue_probe);
        feature_report_ = RHI::negotiate_features(supported_rhi_features, requested.required, requested.optional);
        if (!feature_report_.required_satisfied()) {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                          format("Required RHI features are unavailable: {}",
                                                 feature_set_message(feature_report_.missing_required_features)));
        }
        Foundation::log_info("RHI feature negotiation: required enabled=[{}], optional enabled=[{}], optional unavailable=[{}]",
                             feature_set_message(feature_report_.enabled_required_features),
                             feature_set_message(feature_report_.enabled_optional_features),
                             feature_set_message(feature_report_.unavailable_optional_features));

        const RHI::FeatureSet enabled_rhi_features = feature_report_.enabled_features();
        capabilities_.timeline_semaphores = enabled_rhi_features.has(RHI::Feature::TimelineSynchronization);
        capabilities_.async_compute = enabled_rhi_features.has(RHI::Feature::AsyncCompute);
        capabilities_.raytracing = enabled_rhi_features.has(RHI::Feature::RayTracingPipeline) || enabled_rhi_features.has(RHI::Feature::RayQuery);
        capabilities_.mesh_shaders = enabled_rhi_features.has(RHI::Feature::MeshShader);
        capabilities_.bindless = enabled_rhi_features.has(RHI::Feature::BindlessResources);
        capabilities_.max_frames_in_flight = resolve_max_frames_in_flight(init);

        const EnabledFeatures enabled = resolve_enabled_features(enabled_rhi_features, physicalDevice, supported);
        present_timing_enabled_ = resolve_present_timing(enabled_rhi_features, present_timing_support_);
        EnabledFeatureChain chain{physicalDevice, supported, enabled, present_timing_enabled_, enabled_rhi_features};

        const QueueFamilies families = select_queue_families(physicalDevice, primary_surface, queue_probe, enabled_rhi_features);
        vector<const char *> extensions = collect_device_extensions(physicalDevice, supported, enabled, present_timing_enabled_, families,
                                                                    hdr_metadata_enabled_, primary_surface != VK_NULL_HANDLE);
        const EnabledFeatureChain::OptionalExtensions optional_extensions = chain.add_memory_and_fault_extensions(physicalDevice, extensions);
        vma_extension_flags_ = optional_extensions.vma_extension_flags;
        // Cheaper memory-requirement queries for the allocator (no throwaway buffer or image created just to ask), where the features are on.
        if (chain.features13.maintenance4 == VK_TRUE) {
            vma_extension_flags_ |= VMA_ALLOCATOR_CREATE_KHR_MAINTENANCE4_BIT;
        }
        if (chain.features14.maintenance5 == VK_TRUE) {
            vma_extension_flags_ |= VMA_ALLOCATOR_CREATE_KHR_MAINTENANCE5_BIT;
        }
        Foundation::log_info("Vulkan: {} cost-free core features enabled; pageable device-local memory={}", chain.free_core_features_enabled,
                             optional_extensions.pageable_memory_enabled);
        memory_budget_enabled_ = optional_extensions.memory_budget_enabled;
        device_fault_enabled_ = optional_extensions.device_fault_enabled;

        const u32 graphics_queue_count = preferred_lane_count(this->physicalDevice, families.graphics);
        const u32 present_queue_index = families.graphics.has_value() && families.present.has_value() &&
                                                *families.graphics == *families.present && graphics_queue_count > 1
                                            ? 1u
                                            : 0u;

        // A higher scheduler priority for the graphics queues, where the driver says this process may have it. Off with STURDY_VULKAN_GLOBAL_PRIORITY=default.
        const bool graphics_high_priority = [&]() -> bool {
            static const bool disabled = [] {
                const char *value = std::getenv("STURDY_VULKAN_GLOBAL_PRIORITY");
                return value != nullptr && std::string_view{value} == "default";
            }();
            if (disabled || !families.graphics || !vulkan_has_core(api_version_, VK_API_VERSION_1_4)) {
                return false;
            }
            u32 count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties2(physicalDevice.vk_handle(), &count, nullptr);
            vector<VkQueueFamilyGlobalPriorityProperties> priorities(count, VkQueueFamilyGlobalPriorityProperties{.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES});
            vector<VkQueueFamilyProperties2> properties(count, VkQueueFamilyProperties2{.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
            for (u32 i = 0; i < count; ++i) {
                properties[i].pNext = &priorities[i];
            }
            vkGetPhysicalDeviceQueueFamilyProperties2(physicalDevice.vk_handle(), &count, properties.data());
            if (*families.graphics >= count) {
                return false;
            }
            const VkQueueFamilyGlobalPriorityProperties &family = priorities[*families.graphics];
            for (u32 i = 0; i < family.priorityCount && i < VK_MAX_GLOBAL_PRIORITY_SIZE; ++i) {
                if (family.priorities[i] == VK_QUEUE_GLOBAL_PRIORITY_HIGH) {
                    return true;
                }
            }
            return false;
        }();
        Foundation::log_info("Vulkan: graphics queue global priority HIGH requested={}", graphics_high_priority);

        VulkanDevice::DeviceCreateDesc desc{
            .graphics_queue_family = families.graphics,
            .present_queue_family = families.present,
            .compute_queue_family = families.compute,
            .transfer_queue_family = families.transfer,
            .sparse_queue_family = families.sparse,
            .video_decode_queue_family = families.video_decode,
            .video_encode_queue_family = families.video_encode,
            .present_queue_index = present_queue_index,
            .graphics_queue_high_priority = graphics_high_priority,
            .graphics_queue_count = graphics_queue_count,
            .compute_queue_count = preferred_lane_count(this->physicalDevice, families.compute),
            .transfer_queue_count = preferred_lane_count(this->physicalDevice, families.transfer),
            .sparse_queue_count = preferred_lane_count(this->physicalDevice, families.sparse),
            .video_decode_queue_count = preferred_lane_count(this->physicalDevice, families.video_decode),
            .video_encode_queue_count = preferred_lane_count(this->physicalDevice, families.video_encode),
            .extensions = extensions,
            .api_version = api_version_,
            .features_pnext = &chain.features,
        };
        if (const auto *xr_hooks = init.backend == RHI::BackendType::Vulkan ? static_cast<const VulkanXrHooks *>(init.xr_graphics_hooks) : nullptr;
            xr_hooks != nullptr && xr_hooks->create_device) {
            desc.create_device_hook = &xr_hooks->create_device;
        }

        auto device_result = VulkanDevice::create(this->physicalDevice.vk_handle(), desc);
        if (!device_result.has_value()) [[unlikely]] {
            return graphics_backend_error(device_result.error().code,
                                          format("VulkanDevice::create failed: {}", device_result.error().message));
        }

        this->logicalDevice = std::move(*device_result);
        Foundation::log_info(
            "Logical device created on: {}",
            this->physicalDevice.name());


        auto &device_graphics_queue = this->logicalDevice.graphics_queue();
        if (!device_graphics_queue.has_value()) [[unlikely]] {
            Foundation::log_error("Failed to produce a VkQueue for graphics!");
            return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Failed to get a graphics queue for drawing graphics");
        }
        this->gfxQueue = std::move(*device_graphics_queue);

        if (families.compute.has_value()) {
            if (!this->logicalDevice.compute_queue().has_value()) [[unlikely]] {
                return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Failed to get a dedicated compute queue.");
            }
            Foundation::log_info("Dedicated Vulkan compute queue selected: family={}", *families.compute);
        }

        if (families.transfer.has_value()) {
            if (!this->logicalDevice.transfer_queue().has_value()) [[unlikely]] {
                return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, "Failed to get a dedicated transfer queue.");
            }
            Foundation::log_info("Dedicated Vulkan transfer queue selected: family={} lanes={}", *families.transfer, this->logicalDevice.transfer_queue_lanes().size());
        }
        if (families.compute.has_value()) {
            Foundation::log_info("Vulkan compute queue lanes={}", this->logicalDevice.compute_queue_lanes().size());
        }
        Foundation::log_info("Vulkan graphics queue lanes={}", this->logicalDevice.graphics_queue_lanes().size());
        if (families.sparse.has_value()) {
            Foundation::log_info("Vulkan sparse queue selected: family={} lanes={}", *families.sparse, this->logicalDevice.sparse_queue_lanes().size());
        }
        if (families.video_decode.has_value()) {
            Foundation::log_info("Vulkan video decode queue selected: family={} lanes={}", *families.video_decode, this->logicalDevice.video_decode_queue_lanes().size());
        }
        if (families.video_encode.has_value()) {
            Foundation::log_info("Vulkan video encode queue selected: family={} lanes={}", *families.video_encode, this->logicalDevice.video_encode_queue_lanes().size());
        }
        return {};
    }

    /// Performs the initialize vma operation for `Vulkan` using the supplied arguments.
    ///
    /// @param init `init` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    RendererResult VulkanBackend::initializeVMA(const RendererCreateInfo &init) {
        ZoneScopedN("VulkanBackend::initializeVMA");
        (void)init;

        VulkanAllocator::CreateDesc desc{
            .physical_device = this->physicalDevice.vk_handle(),
            .device = this->logicalDevice.vk_handle(),
            .instance = this->vulkan_instance,
            .api_version = api_version_,
            .flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT | vma_extension_flags_,
        };

        auto allocator_result = VulkanAllocator::create(desc);
        if (!allocator_result.has_value()) [[unlikely]] {
            return graphics_backend_error(allocator_result.error().code,
                                          format("Failed to start VMA: {}", allocator_result.error().message));
        }

        this->vmaAllocator = std::move(*allocator_result);
        Foundation::log_info("Vulkan memory allocator: budget tracking={}, allocation priorities={}",
                             (vma_extension_flags_ & VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT) != 0,
                             (vma_extension_flags_ & VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT) != 0);

        // Diagnostic only — see rebar_heap_size_bytes's own doc comment for why nothing here needs to
        // gate or configure anything; VMA already opportunistically uses whatever it finds.
        constexpr VkDeviceSize rebar_heap_threshold_bytes = 512ull * 1024 * 1024; // 512 MiB
        const VkDeviceSize rebar_heap_size = rebar_heap_size_bytes(this->physicalDevice.memory_properties());
        if (rebar_heap_size >= rebar_heap_threshold_bytes) {
            Foundation::log_info(
                "Vulkan Resizable BAR detected: {:.1f} GiB of DEVICE_LOCAL+HOST_VISIBLE memory "
                "available; DeviceLocal buffers will opportunistically skip staging uploads where VMA "
                "places them there.",
                static_cast<f64>(rebar_heap_size) / (1024.0 * 1024.0 * 1024.0));
        } else if (rebar_heap_size > 0) {
            Foundation::log_info(
                "Vulkan DEVICE_LOCAL+HOST_VISIBLE memory available, but only {:.0f} MiB — likely the "
                "legacy pre-Resizable-BAR aperture, not full Resizable BAR; VMA may still "
                "opportunistically use it for small DeviceLocal allocations.",
                static_cast<f64>(rebar_heap_size) / (1024.0 * 1024.0));
        } else {
            Foundation::log_info(
                "Vulkan Resizable BAR is not available on this GPU/driver; DeviceLocal buffers will "
                "always use a staging-buffer upload.");
        }

        Foundation::log_info("VMA Initialization was a success!");
        return {};
    }

} // namespace SFT::Core::Vulkan
