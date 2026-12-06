#pragma once

#include <Foundation/Foundation.hpp>
#pragma region Imports
#include "volk.h"
#pragma endregion

namespace SFT::Core::Vulkan {

    /// The newest Vulkan the backend knows how to use: the version requested when the instance is created. Where the loader or the GPU
    /// stops short of it, the backend runs on what they report (see `resolve_vulkan_api_version`).
    inline constexpr u32 VULKAN_API_VERSION = VK_API_VERSION_1_4;
    /// The oldest Vulkan the backend runs on. Everything above it that the renderer uses (dynamic rendering, synchronization2) is taken from the
    /// core of the running version where that has it and from the extension it was promoted from where it does not.
    inline constexpr u32 VULKAN_MIN_API_VERSION = VK_API_VERSION_1_2;
    inline constexpr VkFormat SWAPCHAIN_FORMAT = VK_FORMAT_B8G8R8A8_SRGB;
    inline constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;


    inline constexpr u32 DEFAULT_FRAMES_IN_FLIGHT = 2;


    inline constexpr const char *PORTABILITY_SUBSET_EXTENSION_NAME = "VK_KHR_portability_subset";

    /// Performs the sanitize frames in flight operation using the supplied arguments.
    ///
    /// @param requested `requested` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] constexpr u32 sanitize_frames_in_flight(u32 requested) noexcept {
        return requested == 0 ? DEFAULT_FRAMES_IN_FLIGHT : requested;
    }

} // namespace SFT::Core::Vulkan
