#pragma once

#include <RHI/Device.hpp>

#include <vulkan/vulkan_core.h>

#include <algorithm>

namespace SFT::Core::Vulkan {

    /// How the CPU can reach this physical device's fast memory, read from its memory types.
    ///
    /// Memory types that are both DEVICE_LOCAL and HOST_VISIBLE are the window the CPU writes through. How big that window is against the
    /// device-local heaps tells the cases apart:
    ///  - none at all: a discrete GPU without any mappable VRAM (`None`);
    ///  - one a fraction of VRAM, 256 MiB on a PC without Resizable BAR (`SmallAperture`);
    ///  - one covering most of VRAM (`ResizableBar`);
    ///  - an integrated GPU, whose one memory is both (`Unified`).
    ///
    /// @param memory The device's memory heaps and types.
    /// @param integrated Whether the device is an integrated GPU (shares system memory).
    [[nodiscard]] inline RHI::HostVisibleDeviceMemory classify_host_visible_device_memory(const VkPhysicalDeviceMemoryProperties &memory, bool integrated) noexcept {
        constexpr VkMemoryPropertyFlags both = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        VkDeviceSize mappable = 0;
        VkDeviceSize device_local = 0;
        for (uint32_t heap = 0; heap < memory.memoryHeapCount; ++heap) {
            if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                device_local = std::max(device_local, memory.memoryHeaps[heap].size);
            }
        }
        for (uint32_t type = 0; type < memory.memoryTypeCount; ++type) {
            if ((memory.memoryTypes[type].propertyFlags & both) == both) {
                mappable = std::max(mappable, memory.memoryHeaps[memory.memoryTypes[type].heapIndex].size);
            }
        }
        RHI::HostVisibleDeviceMemory result;
        result.bytes = mappable;
        if (mappable == 0) {
            result.kind = RHI::HostVisibleDeviceMemoryKind::None;
        } else if (integrated) {
            result.kind = RHI::HostVisibleDeviceMemoryKind::Unified;
        } else if (mappable >= (VkDeviceSize{512} << 20) && mappable >= device_local / 2) {
            // Without Resizable BAR the window is 256 MiB on every vendor, whatever the card's VRAM; with it, the window is the VRAM (a little
            // less on some drivers, which keep a slice back), so "at least half of it, and more than the fixed window" separates them.
            result.kind = RHI::HostVisibleDeviceMemoryKind::ResizableBar;
        } else {
            result.kind = RHI::HostVisibleDeviceMemoryKind::SmallAperture;
        }
        return result;
    }

} // namespace SFT::Core::Vulkan
