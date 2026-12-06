#pragma once

#include <format>
#include <string>

#include <Core/Vulkan/VulkanConstants.hpp>

namespace SFT::Core::Vulkan {

    /// Drops the patch (and variant) of a Vulkan version: core functionality is decided by major.minor alone.
    [[nodiscard]] constexpr u32 vulkan_major_minor(u32 version) noexcept {
        return VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), 0);
    }

    /// The Vulkan version a device runs at: the lowest of what its driver supports, what the instance was created for (itself capped by the
    /// loader) and what the backend knows (`VULKAN_API_VERSION`). Core functionality of exactly this version is available; anything newer
    /// comes from extensions or is not used.
    [[nodiscard]] constexpr u32 resolve_vulkan_api_version(u32 device_version, u32 instance_version) noexcept {
        u32 version = vulkan_major_minor(device_version);
        if (const u32 instance = vulkan_major_minor(instance_version); instance < version) {
            version = instance;
        }
        if (const u32 supported = vulkan_major_minor(VULKAN_API_VERSION); supported < version) {
            version = supported;
        }
        return version;
    }

    /// Whether `version` includes the core of `level` (for instance `vulkan_has_core(version, VK_API_VERSION_1_3)`).
    [[nodiscard]] constexpr bool vulkan_has_core(u32 version, u32 level) noexcept {
        return vulkan_major_minor(version) >= vulkan_major_minor(level);
    }

    /// "1.3", for logs.
    [[nodiscard]] inline std::string vulkan_version_label(u32 version) {
        return std::format("{}.{}", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version));
    }

    /// Test aids, read from the environment so the fallback paths can be exercised on a GPU that has everything:
    ///  - `STURDY_VULKAN_MAX_API_VERSION=1.2` (or `1.3`) makes the backend run at most at that version, which routes dynamic rendering and
    ///    synchronization2 through their extensions exactly as on an older driver.
    ///  - `STURDY_VULKAN_DISABLE_DYNAMIC_RENDERING=1` makes the device act as if it had no dynamic rendering, so passes use render passes.
    /// `apply_api_version_override` returns `version` lowered to the cap, if one is set.
    [[nodiscard]] u32 apply_api_version_override(u32 version) noexcept;
    [[nodiscard]] bool dynamic_rendering_disabled_by_environment() noexcept;

    /// Points the core Vulkan 1.3 entry points at the extension entry points they were promoted from, for a device running below 1.3.
    ///
    /// The renderer is written against the core names (`vkCmdBeginRendering`, `vkQueueSubmit2`, ...), which a 1.2 device does not have. The
    /// promoted functions keep their signatures and semantics, so a device that enabled the extension can run the very same calls through
    /// it. Call after `volkLoadDevice`; does nothing from 1.3 up, where the core pointers are the real ones.
    void apply_promoted_entry_point_fallbacks(u32 device_version) noexcept;

} // namespace SFT::Core::Vulkan
