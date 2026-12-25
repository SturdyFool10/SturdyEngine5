// Reading how the CPU can reach a Vulkan device's fast memory (Resizable BAR) from its memory types, and which buffers the placement policy
// sends there. No GPU: the memory layouts are the ones real drivers report.

#include <Core/Vulkan/VulkanHostVisibleMemory.hpp>

#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace SFT;
using namespace SFT::Core::Vulkan;
using RHI::HostVisibleDeviceMemoryKind;

namespace {
    int failures = 0;
    void check(bool condition, const char *description) {
        if (!condition) {
            std::fprintf(stderr, "HostVisibleMemoryTest: %s\n", description);
            ++failures;
        }
    }

    constexpr VkDeviceSize MiB = VkDeviceSize{1} << 20;
    constexpr VkDeviceSize GiB = VkDeviceSize{1} << 30;
    constexpr VkMemoryPropertyFlags device_local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    constexpr VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    constexpr VkMemoryPropertyFlags both = device_local | host;

    struct Layout {
        VkPhysicalDeviceMemoryProperties properties{};
        void heap(VkDeviceSize size, bool local) {
            properties.memoryHeaps[properties.memoryHeapCount++] = {size, local ? VK_MEMORY_HEAP_DEVICE_LOCAL_BIT : VkMemoryHeapFlags{0}};
        }
        void type(VkMemoryPropertyFlags flags, uint32_t heap_index) {
            properties.memoryTypes[properties.memoryTypeCount++] = {flags, heap_index};
        }
    };

    /// A discrete card as drivers lay it out: VRAM, system memory, and the CPU-visible window into VRAM.
    Layout discrete(VkDeviceSize vram, VkDeviceSize window) {
        Layout layout;
        layout.heap(vram, true);
        layout.heap(32 * GiB, false);
        layout.type(device_local, 0);
        layout.type(host, 1);
        if (window != 0) {
            layout.heap(window, true);
            layout.type(both, 2);
        }
        return layout;
    }
} // namespace

int main() {
    // 256 MiB window on a 16 GiB card: no Resizable BAR.
    {
        const auto kind = classify_host_visible_device_memory(discrete(16 * GiB, 256 * MiB).properties, false);
        check(kind.kind == HostVisibleDeviceMemoryKind::SmallAperture && kind.bytes == 256 * MiB && !kind.usable(), "a 256 MiB window is a small aperture and not used");
    }
    // The window is the whole VRAM: Resizable BAR.
    {
        const auto kind = classify_host_visible_device_memory(discrete(16 * GiB, 16 * GiB).properties, false);
        check(kind.kind == HostVisibleDeviceMemoryKind::ResizableBar && kind.bytes == 16 * GiB && kind.usable(), "a VRAM-sized window is Resizable BAR");
    }
    // A driver that keeps a slice of VRAM back still counts.
    {
        const auto kind = classify_host_visible_device_memory(discrete(16 * GiB, 16 * GiB - 256 * MiB).properties, false);
        check(kind.kind == HostVisibleDeviceMemoryKind::ResizableBar, "a window a little short of VRAM is Resizable BAR");
    }
    // A small card whose whole VRAM is smaller than the threshold is not "resizable" just because the window covers it.
    {
        const auto kind = classify_host_visible_device_memory(discrete(256 * MiB, 256 * MiB).properties, false);
        check(kind.kind == HostVisibleDeviceMemoryKind::SmallAperture, "a window under 512 MiB never counts, whatever the VRAM");
    }
    // A window of a quarter of VRAM above the fixed size is partial, not resizable.
    {
        const auto kind = classify_host_visible_device_memory(discrete(16 * GiB, 4 * GiB).properties, false);
        check(kind.kind == HostVisibleDeviceMemoryKind::SmallAperture, "a window under half of VRAM is not Resizable BAR");
    }
    // No window at all.
    {
        const auto kind = classify_host_visible_device_memory(discrete(8 * GiB, 0).properties, false);
        check(kind.kind == HostVisibleDeviceMemoryKind::None && kind.bytes == 0 && !kind.usable(), "no host-visible device-local type means none");
    }
    // An integrated GPU: one memory, both properties.
    {
        Layout layout;
        layout.heap(24 * GiB, true);
        layout.type(both, 0);
        const auto kind = classify_host_visible_device_memory(layout.properties, true);
        check(kind.kind == HostVisibleDeviceMemoryKind::Unified && kind.usable(), "an integrated GPU is unified");
    }
    // Which buffers the GPU reads directly.
    using RHI::BufferUsage;
    check(RHI::gpu_reads_directly(BufferUsage::Uniform) && RHI::gpu_reads_directly(BufferUsage::Vertex | BufferUsage::TransferDst), "uniform and vertex buffers are read directly");
    check(!RHI::gpu_reads_directly(BufferUsage::TransferSrc) && !RHI::gpu_reads_directly(BufferUsage::None), "a staging buffer is only copied from");
    check(std::string_view{RHI::host_visible_device_memory_kind_name(HostVisibleDeviceMemoryKind::ResizableBar)} == "resizable BAR", "kinds have names");
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
