#include <Core/Vulkan/VulkanApiLevel.hpp>

#include <mutex>
#include <volk.h>

#include <cstdio>
#include <cstdlib>

// The promoted PFN typedefs are distinct types with identical signatures, hence the cast. A missing extension pointer is copied as null on
// purpose: below 1.3 a loader may hand out a non-null stub for a core name the driver does not implement, and null is the honest answer for
// "this device cannot do that".
#define STURDY_VK_PROMOTED(core, extension) core = reinterpret_cast<decltype(core)>(extension)

namespace SFT::Core::Vulkan {

    u32 apply_api_version_override(u32 version) noexcept {
        const char *cap = std::getenv("STURDY_VULKAN_MAX_API_VERSION");
        if (cap == nullptr || *cap == '\0') {
            return version;
        }
        unsigned major = 0;
        unsigned minor = 0;
        if (std::sscanf(cap, "%u.%u", &major, &minor) != 2) {
            return version;
        }
        const u32 capped = VK_MAKE_API_VERSION(0, major, minor, 0);
        // Never below the floor: a cap under 1.2 would only produce a device the backend cannot run.
        const u32 limit = vulkan_major_minor(capped) < VULKAN_MIN_API_VERSION ? VULKAN_MIN_API_VERSION : vulkan_major_minor(capped);
        return vulkan_major_minor(version) < limit ? version : limit;
    }

    bool dynamic_rendering_disabled_by_environment() noexcept {
        const char *value = std::getenv("STURDY_VULKAN_DISABLE_DYNAMIC_RENDERING");
        return value != nullptr && *value != '\0' && *value != '0';
    }

    namespace {
        struct LoaderState {
            std::mutex mutex;
            int live = 0;
            VkInstance reference = VK_NULL_HANDLE;
            bool reference_headless = true;
        };

        LoaderState &loader_state() {
            static LoaderState state;
            return state;
        }
    } // namespace

    void loader_instance_created(VkInstance instance, bool headless) {
        LoaderState &s = loader_state();
        std::lock_guard lock(s.mutex);
        ++s.live;
        if (s.live == 1 || (!headless && s.reference_headless) || !headless) {
            // the first, or one with windows' extensions: its pointers are the ones to share
            volkLoadInstance(instance);
            s.reference = instance;
            s.reference_headless = headless;
        } else if (s.reference != VK_NULL_HANDLE) {
            // another windowless one: take the pointers back from the reference, away from whichever device had loaded its own
            volkLoadInstance(s.reference);
        } else {
            volkLoadInstance(instance);
        }
    }

    void loader_instance_destroyed(VkInstance instance) {
        LoaderState &s = loader_state();
        std::lock_guard lock(s.mutex);
        --s.live;
        if (s.reference == instance) {
            // the pointers stay valid (they are the loader's, not the instance's) but are no longer a source to reload from
            s.reference = VK_NULL_HANDLE;
            s.reference_headless = true;
        }
    }

    bool loader_device_may_load_direct() noexcept {
        LoaderState &s = loader_state();
        std::lock_guard lock(s.mutex);
        return s.live <= 1;
    }

    void apply_promoted_entry_point_fallbacks(u32 device_version) noexcept {
        if (vulkan_has_core(device_version, VK_API_VERSION_1_3)) {
            return;
        }

        // VK_KHR_dynamic_rendering
        STURDY_VK_PROMOTED(vkCmdBeginRendering, vkCmdBeginRenderingKHR);
        STURDY_VK_PROMOTED(vkCmdEndRendering, vkCmdEndRenderingKHR);

        // VK_KHR_synchronization2
        STURDY_VK_PROMOTED(vkQueueSubmit2, vkQueueSubmit2KHR);
        STURDY_VK_PROMOTED(vkCmdPipelineBarrier2, vkCmdPipelineBarrier2KHR);
        STURDY_VK_PROMOTED(vkCmdSetEvent2, vkCmdSetEvent2KHR);
        STURDY_VK_PROMOTED(vkCmdResetEvent2, vkCmdResetEvent2KHR);
        STURDY_VK_PROMOTED(vkCmdWaitEvents2, vkCmdWaitEvents2KHR);
        STURDY_VK_PROMOTED(vkCmdWriteTimestamp2, vkCmdWriteTimestamp2KHR);

        // VK_EXT_extended_dynamic_state
        STURDY_VK_PROMOTED(vkCmdSetCullMode, vkCmdSetCullModeEXT);
        STURDY_VK_PROMOTED(vkCmdSetFrontFace, vkCmdSetFrontFaceEXT);
        STURDY_VK_PROMOTED(vkCmdSetPrimitiveTopology, vkCmdSetPrimitiveTopologyEXT);
        STURDY_VK_PROMOTED(vkCmdSetViewportWithCount, vkCmdSetViewportWithCountEXT);
        STURDY_VK_PROMOTED(vkCmdSetScissorWithCount, vkCmdSetScissorWithCountEXT);
        STURDY_VK_PROMOTED(vkCmdBindVertexBuffers2, vkCmdBindVertexBuffers2EXT);
        STURDY_VK_PROMOTED(vkCmdSetDepthTestEnable, vkCmdSetDepthTestEnableEXT);
        STURDY_VK_PROMOTED(vkCmdSetDepthWriteEnable, vkCmdSetDepthWriteEnableEXT);
        STURDY_VK_PROMOTED(vkCmdSetDepthCompareOp, vkCmdSetDepthCompareOpEXT);
        STURDY_VK_PROMOTED(vkCmdSetDepthBoundsTestEnable, vkCmdSetDepthBoundsTestEnableEXT);
        STURDY_VK_PROMOTED(vkCmdSetStencilTestEnable, vkCmdSetStencilTestEnableEXT);
        STURDY_VK_PROMOTED(vkCmdSetStencilOp, vkCmdSetStencilOpEXT);

        // VK_EXT_extended_dynamic_state2
        STURDY_VK_PROMOTED(vkCmdSetRasterizerDiscardEnable, vkCmdSetRasterizerDiscardEnableEXT);
        STURDY_VK_PROMOTED(vkCmdSetDepthBiasEnable, vkCmdSetDepthBiasEnableEXT);
        STURDY_VK_PROMOTED(vkCmdSetPrimitiveRestartEnable, vkCmdSetPrimitiveRestartEnableEXT);
    }

#undef STURDY_VK_PROMOTED

} // namespace SFT::Core::Vulkan
