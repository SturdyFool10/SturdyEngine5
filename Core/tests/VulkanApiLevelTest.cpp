// CPU-only check of how the Vulkan backend settles on the version it runs at, and of the entry-point fallbacks that make a Vulkan 1.2 device
// run the renderer's Vulkan 1.3 calls (`vkCmdBeginRendering`, `vkQueueSubmit2`, ...) through the extensions they were promoted from. No GPU needed:
// the volk function pointers are plain globals, so the test plants stand-ins in them.

#include <Core/Vulkan/VulkanApiLevel.hpp>
#include <Core/Vulkan/VulkanFeatures.hpp>
#include <RHI/Features.hpp>

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

    using namespace SFT::Core::Vulkan;

    int g_failures = 0;

    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
    }

    void VKAPI_CALL begin_rendering_standin(VkCommandBuffer, const VkRenderingInfo *) {}
    void VKAPI_CALL end_rendering_standin(VkCommandBuffer) {}
    VkResult VKAPI_CALL queue_submit2_standin(VkQueue, uint32_t, const VkSubmitInfo2 *, VkFence) { return VK_SUCCESS; }
    void VKAPI_CALL set_cull_mode_standin(VkCommandBuffer, VkCullModeFlags) {}

} // namespace

int main() {
    // The version a device runs at is the lowest of the device, the instance and the backend's own newest.
    check(resolve_vulkan_api_version(VK_API_VERSION_1_4, VK_API_VERSION_1_4) == VK_API_VERSION_1_4, "1.4 device on a 1.4 instance runs 1.4");
    check(resolve_vulkan_api_version(VK_API_VERSION_1_3, VK_API_VERSION_1_4) == VK_API_VERSION_1_3, "a 1.3 device on a 1.4 instance runs 1.3");
    check(resolve_vulkan_api_version(VK_API_VERSION_1_2, VK_API_VERSION_1_4) == VK_API_VERSION_1_2, "a 1.2 device on a 1.4 instance runs 1.2");
    check(resolve_vulkan_api_version(VK_API_VERSION_1_4, VK_API_VERSION_1_3) == VK_API_VERSION_1_3, "a 1.4 device on a 1.3 instance runs 1.3");
    check(resolve_vulkan_api_version(VK_MAKE_API_VERSION(0, 1, 2, 198), VK_API_VERSION_1_4) == VK_API_VERSION_1_2,
          "the patch level of a device's version is ignored");
    check(resolve_vulkan_api_version(VK_MAKE_API_VERSION(0, 1, 5, 0), VK_MAKE_API_VERSION(0, 1, 5, 0)) == VULKAN_API_VERSION,
          "a version newer than the backend knows is capped at the one it knows");

    check(vulkan_has_core(VK_API_VERSION_1_3, VK_API_VERSION_1_3), "1.3 has the 1.3 core");
    check(vulkan_has_core(VK_API_VERSION_1_4, VK_API_VERSION_1_3), "1.4 has the 1.3 core");
    check(!vulkan_has_core(VK_API_VERSION_1_2, VK_API_VERSION_1_3), "1.2 does not have the 1.3 core");
    check(vulkan_has_core(VK_MAKE_API_VERSION(0, 1, 2, 198), VULKAN_MIN_API_VERSION), "1.2.198 meets the floor");
    check(!vulkan_has_core(VK_API_VERSION_1_1, VULKAN_MIN_API_VERSION), "1.1 is below the floor");
    check(vulkan_version_label(VK_MAKE_API_VERSION(0, 1, 3, 280)) == "1.3", "the label is major.minor");

    // The extension catalog knows what each extension was promoted into, which is how "is this usable at the version I run at" is answered.
    check(vulkan_extension_promoted_version("VK_KHR_dynamic_rendering") == VK_API_VERSION_1_3, "dynamic rendering was promoted in 1.3");
    check(vulkan_extension_promoted_version("VK_KHR_synchronization2") == VK_API_VERSION_1_3, "synchronization2 was promoted in 1.3");
    check(vulkan_extension_promoted_version("VK_KHR_timeline_semaphore") == VK_API_VERSION_1_2, "timeline semaphores were promoted in 1.2");
    check(vulkan_extension_promoted_version("VK_KHR_swapchain") == 0, "an extension that was never promoted reports 0");
    check(vulkan_extension_promoted_version("VK_NOT_AN_EXTENSION") == 0, "an unknown extension reports 0");

    // The curated list of wanted features: what drives simplicity, speed in common work and better paradigms, not everything a device has.
    {
        const SFT::RHI::FeatureSet wanted = SFT::RHI::wanted_features();
        using F = SFT::RHI::Feature;
        for (const F feature : {F::DynamicRendering, F::Synchronization2, F::BindlessResources, F::MultiDrawIndirect, F::DrawIndirectCount,
                                F::SwapchainMaintenance, F::ExtendedDynamicState, F::SubgroupOperations, F::ImageCubeArray}) {
            check(wanted.has(feature), "a feature that earns its place is wanted");
        }
        for (const F feature : {F::RayQuery, F::AccelerationStructures, F::MeshShader, F::VideoDecodeQueue, F::SparseBinding, F::WideLines,
                                F::ShaderFloat64, F::ShaderInt64, F::Multiview, F::GeometryShader, F::LogicOp, F::ExternalMemory}) {
            check(!wanted.has(feature), "a feature that only a specific application needs is not wanted by default");
        }
    }

    // The extensions a version made core, as a device at that version has them.
    const auto promoted_at = [](u32 version, std::string_view name) {
        bool found = false;
        for_each_promoted_extension(version, [&](std::string_view promoted) { found = found || promoted == name; });
        return found;
    };
    check(promoted_at(VK_API_VERSION_1_3, "VK_KHR_dynamic_rendering"), "a 1.3 device has dynamic rendering without listing it");
    check(!promoted_at(VK_API_VERSION_1_2, "VK_KHR_dynamic_rendering"), "a 1.2 device does not");
    check(promoted_at(VK_API_VERSION_1_2, "VK_KHR_timeline_semaphore"), "a 1.2 device has timeline semaphores");
    check(promoted_at(VK_API_VERSION_1_4, "VK_KHR_synchronization2"), "a 1.4 device keeps what 1.3 made core");

    // The test aids: the cap lowers a version, never raises it, and never goes below the floor.
    setenv("STURDY_VULKAN_MAX_API_VERSION", "1.2", 1);
    check(apply_api_version_override(VK_API_VERSION_1_4) == VK_API_VERSION_1_2, "a 1.2 cap lowers a 1.4 device to 1.2");
    check(apply_api_version_override(VK_API_VERSION_1_2) == VK_API_VERSION_1_2, "a 1.2 cap leaves a 1.2 device alone");
    setenv("STURDY_VULKAN_MAX_API_VERSION", "1.0", 1);
    check(apply_api_version_override(VK_API_VERSION_1_4) == VULKAN_MIN_API_VERSION, "a cap under the floor is held at the floor");
    setenv("STURDY_VULKAN_MAX_API_VERSION", "garbage", 1);
    check(apply_api_version_override(VK_API_VERSION_1_4) == VK_API_VERSION_1_4, "an unreadable cap is ignored");
    unsetenv("STURDY_VULKAN_MAX_API_VERSION");
    check(apply_api_version_override(VK_API_VERSION_1_4) == VK_API_VERSION_1_4, "no cap leaves the version alone");
    unsetenv("STURDY_VULKAN_DISABLE_DYNAMIC_RENDERING");
    check(!dynamic_rendering_disabled_by_environment(), "dynamic rendering is on unless disabled");
    setenv("STURDY_VULKAN_DISABLE_DYNAMIC_RENDERING", "1", 1);
    check(dynamic_rendering_disabled_by_environment(), "the environment can disable dynamic rendering");
    unsetenv("STURDY_VULKAN_DISABLE_DYNAMIC_RENDERING");

    // Below 1.3 the core names are bound to the extensions, a missing extension giving null.
    vkCmdBeginRendering = nullptr;
    vkCmdBeginRenderingKHR = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(&begin_rendering_standin);
    vkCmdEndRendering = reinterpret_cast<PFN_vkCmdEndRendering>(&end_rendering_standin); // a stub the loader might hand out
    vkCmdEndRenderingKHR = nullptr;
    vkQueueSubmit2 = nullptr;
    vkQueueSubmit2KHR = reinterpret_cast<PFN_vkQueueSubmit2KHR>(&queue_submit2_standin);
    vkCmdSetCullMode = nullptr;
    vkCmdSetCullModeEXT = reinterpret_cast<PFN_vkCmdSetCullModeEXT>(&set_cull_mode_standin);
    apply_promoted_entry_point_fallbacks(VK_API_VERSION_1_2);
    check(reinterpret_cast<void *>(vkCmdBeginRendering) == reinterpret_cast<void *>(&begin_rendering_standin),
          "on 1.2 vkCmdBeginRendering runs vkCmdBeginRenderingKHR");
    check(vkCmdEndRendering == nullptr, "on 1.2 a missing extension entry point leaves the core name null, not a loader stub");
    check(reinterpret_cast<void *>(vkQueueSubmit2) == reinterpret_cast<void *>(&queue_submit2_standin),
          "on 1.2 vkQueueSubmit2 runs vkQueueSubmit2KHR");
    check(reinterpret_cast<void *>(vkCmdSetCullMode) == reinterpret_cast<void *>(&set_cull_mode_standin),
          "on 1.2 vkCmdSetCullMode runs vkCmdSetCullModeEXT");

    // From 1.3 up the core pointers are the real ones and stay as they are.
    vkCmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(&end_rendering_standin);
    apply_promoted_entry_point_fallbacks(VK_API_VERSION_1_3);
    check(reinterpret_cast<void *>(vkCmdBeginRendering) == reinterpret_cast<void *>(&end_rendering_standin),
          "on 1.3 the core entry points are left alone");
    apply_promoted_entry_point_fallbacks(VK_API_VERSION_1_4);
    check(reinterpret_cast<void *>(vkCmdBeginRendering) == reinterpret_cast<void *>(&end_rendering_standin),
          "on 1.4 the core entry points are left alone");

    return g_failures == 0 ? 0 : 1;
}
