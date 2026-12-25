// Every GPU allocation is accounted for: the RHI's memory report lists buffers, textures, placed-texture heaps and upload staging as they are
// created, the allocator's own total never differs from what is tracked (no hidden allocation), and everything is gone again after it is
// destroyed. SKIPs (exit 0) without a Vulkan device.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Renderer/RendererModule.hpp>
#include <RHI/RHI.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <cstdlib>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {
    using namespace SFT;
    int g_failures = 0;
    void check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
    }
    u64 count_of(const RHI::MemoryReport &report, RHI::AllocationKind kind) { return report.by_kind[static_cast<usize>(kind)].live_count; }
} // namespace

int main() {
    // Take the staging path even where device-local memory is host-visible (resizable BAR), so an upload allocates staging memory.
    setenv("STURDY_RHI_FORCE_STAGED_UPLOADS", "1", 1);
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "GpuMemoryTrackingGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    Renderer::Renderer renderer;
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "GpuMemoryTrackingGpuTest";
        info.window = &window;
        auto surface = renderer.initialize(info);
        if (!surface) {
            skip_reason = surface.error().message;
            return false;
        }
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    RHI::RhiDevice *device = renderer.rhi_device();
    if (device == nullptr) {
        std::cout << "SKIP: no RHI device\n";
        return 0;
    }

    const auto report = [&] {
        auto result = device->memory_report();
        check(result.has_value(), "the device reports its allocations");
        return result ? *result : RHI::MemoryReport{};
    };

    // Whatever the renderer allocated for itself is the baseline; everything below is measured against it.
    device->wait_idle();
    const RHI::MemoryReport baseline = report();
    check(baseline.allocator_measured, "the allocator's own total is measured");
    check(baseline.untracked_bytes() == 0, "no allocation is hidden from the tracker at the start (untracked " + std::to_string(baseline.untracked_bytes()) + ")");

    // Buffers, a texture, a heap with a placed texture, and a staged upload.
    constexpr u64 kBufferSize = 1u << 20;
    auto device_buffer = device->create_buffer(RHI::BufferDesc{.size = kBufferSize, .usage = RHI::BufferUsage::Storage | RHI::BufferUsage::TransferDst,
                                                               .memory = RHI::MemoryLocation::DeviceLocal, .label = "tracked device buffer"});
    auto upload_buffer = device->create_buffer(RHI::BufferDesc{.size = 64 * 1024, .usage = RHI::BufferUsage::TransferSrc,
                                                               .memory = RHI::MemoryLocation::HostUpload, .label = "tracked upload buffer"});
    const RHI::TextureDesc texture_desc{.dimension = RHI::TextureDimension::Dim2D, .format = RHI::Format::RGBA8Unorm,
                                        .extent = {256, 256, 1}, .usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferDst,
                                        .label = "tracked texture"};
    auto texture = device->create_texture(texture_desc);
    const RHI::TextureDesc members[] = {texture_desc};
    auto heap = device->create_memory_heap(members, "tracked heap");
    check(device_buffer && upload_buffer && texture && heap, "create the resources");
    RHI::TextureHandle placed;
    if (heap) {
        auto placed_result = device->create_placed_texture(*heap, texture_desc);
        check(placed_result.has_value(), "create a placed texture");
        if (placed_result) placed = *placed_result;
    }

    const std::vector<std::byte> data(4096, std::byte{7});
    if (device_buffer) check(device->write_buffer(*device_buffer, 0, data).has_value(), "stage an upload");

    const RHI::MemoryReport during = report();
    check(count_of(during, RHI::AllocationKind::Buffer) >= count_of(baseline, RHI::AllocationKind::Buffer) + 2, "both buffers are listed");
    check(count_of(during, RHI::AllocationKind::Texture) >= count_of(baseline, RHI::AllocationKind::Texture) + 1, "the textures are listed");
    check(count_of(during, RHI::AllocationKind::MemoryHeap) == count_of(baseline, RHI::AllocationKind::MemoryHeap) + 1, "the heap is listed");
    check(during.live_bytes >= baseline.live_bytes + kBufferSize, "the live total grew by at least the big buffer");
    check(during.untracked_bytes() == 0, "no allocation is hidden while resources exist (untracked " + std::to_string(during.untracked_bytes()) + ")");
    for (const RHI::TrackedAllocation &allocation : during.live) {
        check(allocation.size_bytes > 0, "every listed allocation has a size");
    }

    // An application's own allocation (made through native handles, outside the RHI) can be registered and shows up too, however large.
    RHI::AllocationTracker *tracker = device->allocation_tracker();
    check(tracker != nullptr, "the device exposes its allocation tracker");
    u64 external = 0;
    if (tracker != nullptr) {
        external = tracker->track_external(u64{1} << 33, true, "application memory");
        const RHI::MemoryReport with_external = report();
        check(count_of(with_external, RHI::AllocationKind::External) == 1, "the external allocation is listed");
        check(with_external.untracked_bytes() == 0, "registered external memory does not read as a hidden allocation");
        check(tracker->release_external(external), "release the external registration");
    }

    // The upload's staging memory is returned once the GPU has finished with it.
    device->wait_idle();
    const RHI::MemoryReport settled = report();
    check(count_of(settled, RHI::AllocationKind::Staging) == 0, "staging memory is freed after the upload finished");

    // Destroying everything returns the counts to the baseline.
    if (placed.is_valid()) device->destroy_texture(placed);
    if (heap) device->destroy_memory_heap(*heap);
    if (texture) device->destroy_texture(*texture);
    if (upload_buffer) device->destroy_buffer(*upload_buffer);
    if (device_buffer) device->destroy_buffer(*device_buffer);
    device->wait_idle();
    const RHI::MemoryReport after = report();
    check(after.live_count == baseline.live_count, "every allocation was freed (live " + std::to_string(after.live_count) + ", baseline " + std::to_string(baseline.live_count) + ")");
    check(after.live_bytes == baseline.live_bytes, "every byte was freed");
    check(after.untracked_bytes() == 0, "no allocation is hidden at the end (untracked " + std::to_string(after.untracked_bytes()) + ")");
    check(after.swept_count == 0, "nothing needed the teardown sweep");

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GpuMemoryTrackingGpuTest passed\n";
    return 0;
}
