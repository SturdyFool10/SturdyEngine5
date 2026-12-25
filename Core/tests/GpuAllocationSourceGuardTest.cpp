// No GPU allocation can be hidden from the tracker: device memory is only ever allocated by a short list of audited files, and every one of
// them registers what it allocates. A new `vmaCreateBuffer`, `vmaAllocateMemory`, `vkAllocateMemory` ... anywhere else fails this test until the
// file is audited and added here. (The buffer and image creators are also private to `VulkanAllocator`, which the compiler enforces.)

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {
    struct Audited {
        std::string_view file;
        /// The file that must contain `registers_with`, so the allocation is registered: the file itself, or the header that restricts who
        /// may call it.
        std::string_view proof_file;
        std::string_view registers_with;
    };

    // Files that allocate device memory, and how each registers it.
    constexpr Audited kAudited[] = {
        // vmaCreateBuffer / vmaCreateImage: the creators are private, with only VulkanAllocator (which registers) as a friend.
        {"Vulkan/VulkanBuffer.cpp", "Vulkan/VulkanBuffer.hpp", "friend class VulkanAllocator"},
        {"Vulkan/VulkanImage.cpp", "Vulkan/VulkanImage.hpp", "friend class VulkanAllocator"},
        // vmaAllocateMemory for placed-texture heaps.
        {"Vulkan/Rhi/VulkanRhiBridgeTextures.cpp", "Vulkan/Rhi/VulkanRhiBridgeTextures.cpp", "tracker().track"},
        // vkAllocateMemory for imported shared images (Windows).
        {"Vulkan/Rhi/VulkanRhiBridgeComposition.cpp", "Vulkan/Rhi/VulkanRhiBridgeComposition.cpp", "tracker->track"},
        // WebGPU: buffers, the readback companion, textures and the push-constant ring.
        {"WebGPU/RHI/WebGpuDeviceResources.cpp", "WebGPU/RHI/WebGpuDeviceResources.cpp", "allocation_tracker_.track"},
        {"WebGPU/RHI/WebGpuDevicePushConstants.cpp", "WebGPU/RHI/WebGpuDevicePushConstants.cpp", "allocation_tracker_.track"},
        // D3D12: buffers, textures and the staging pool; acceleration structures; query readback; transient uploads.
        {"D3D12/RHI/D3D12DeviceResources.cpp", "D3D12/RHI/D3D12DeviceResources.cpp", "track_resource("},
        {"D3D12/RHI/D3D12DeviceRayTracing.cpp", "D3D12/RHI/D3D12DeviceRayTracing.cpp", "track_resource("},
        {"D3D12/RHI/D3D12DeviceQueries.cpp", "D3D12/RHI/D3D12DeviceQueries.cpp", "track_resource("},
        {"D3D12/RHI/D3D12CommandEncoder.cpp", "D3D12/RHI/D3D12CommandEncoder.cpp", "track_resource("},
        // Metal: buffers, textures, acceleration structures, query samples, and the staging a command buffer keeps alive.
        {"Metal/RHI/MetalDevice.mm", "Metal/RHI/MetalDevice.mm", "allocation_tracker_.track"},
        {"Metal/RHI/MetalCommandEncoder.mm", "Metal/RHI/MetalCommandEncoder.mm", "track_transient_buffer"},
    };

    constexpr std::string_view kRawAllocationCalls[] = {
        "vmaCreateBuffer(",  "vmaCreateImage(",       "vmaAllocateMemory(",      "vmaAllocateMemoryPages(", "vmaAllocateMemoryForBuffer(",
        "vmaAllocateMemoryForImage(", "vmaCreateAliasingBuffer(", "vmaCreateAliasingImage(", "vmaCreateBufferWithAlignment(", "vkAllocateMemory(",
        // WebGPU
        "wgpuDeviceCreateBuffer(", "wgpuDeviceCreateTexture(",
        // D3D12 (D3D12MA's CreateResource is the allocator's own entry point)
        "CreateCommittedResource(", "CreatePlacedResource(", "CreateReservedResource(", "->CreateResource(", "->CreateHeap(",
        // Metal
        "newBufferWith", "newTextureWith", "newHeapWith", "newAccelerationStructureWith", "newCounterSampleBuffer",
    };

    std::string read_file(const fs::path &path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    /// The text with `//` comments blanked, so a doc comment that names a call does not count as a call.
    std::string without_line_comments(std::string text) {
        std::size_t pos = 0;
        while ((pos = text.find("//", pos)) != std::string::npos) {
            const std::size_t end = text.find('\n', pos);
            const std::size_t stop = end == std::string::npos ? text.size() : end;
            std::fill(text.begin() + static_cast<std::ptrdiff_t>(pos), text.begin() + static_cast<std::ptrdiff_t>(stop), ' ');
            pos = stop;
        }
        return text;
    }
} // namespace

int main() {
    const fs::path core = fs::path(__FILE__).parent_path().parent_path() / "src" / "Core";
    if (!fs::exists(core)) {
        std::puts("SKIP: the engine sources are not next to this test");
        return 0;
    }
    int failures = 0;
    std::size_t scanned = 0;
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(core)) {
        const std::string extension = entry.path().extension().string();
        if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".hpp" && extension != ".mm")) continue;
        ++scanned;
        const std::string relative = fs::relative(entry.path(), core).generic_string();
        const std::string code = without_line_comments(read_file(entry.path()));
        const auto audited = std::ranges::find_if(kAudited, [&](const Audited &a) { return a.file == relative; });
        for (std::string_view call : kRawAllocationCalls) {
            if (code.find(call) == std::string::npos) continue;
            if (audited == std::end(kAudited)) {
                std::fprintf(stderr, "UNAUDITED GPU allocation: %s calls %.*s; route it through VulkanAllocator or audit and list the file\n",
                             relative.c_str(), static_cast<int>(call.size()), call.data());
                ++failures;
            } else if (without_line_comments(read_file(core / audited->proof_file)).find(audited->registers_with) == std::string::npos) {
                std::fprintf(stderr, "%s allocates GPU memory but %.*s no longer has \"%.*s\" to register it\n", relative.c_str(),
                             static_cast<int>(audited->proof_file.size()), audited->proof_file.data(),
                             static_cast<int>(audited->registers_with.size()), audited->registers_with.data());
                ++failures;
            }
        }
    }
    // The one place buffers and images are registered.
    const std::string allocator = without_line_comments(read_file(core / "Vulkan/VulkanAllocator.cpp"));
    for (std::string_view needed : {"tracker_->track(", "tracker_->sweep("}) {
        if (allocator.find(needed) == std::string::npos) {
            std::fprintf(stderr, "VulkanAllocator.cpp no longer calls %.*s\n", static_cast<int>(needed.size()), needed.data());
            ++failures;
        }
    }
    if (scanned < 20) {
        std::fprintf(stderr, "scanned only %zu files under %s: the guard is not looking at the sources\n", scanned, core.string().c_str());
        ++failures;
    }
    if (failures != 0) return 1;
    std::printf("GpuAllocationSourceGuardTest passed (%zu files scanned)\n", scanned);
    return 0;
}
