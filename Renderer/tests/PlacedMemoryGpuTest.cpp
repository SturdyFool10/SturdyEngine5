// Placed (aliasing) memory on a real device: two textures of different formats and sizes are created on one memory heap, each is written and read
// back on its own (alone in the memory at that moment, as aliasing requires), a texture that does not fit the heap is refused, and the heap goes
// away after its textures. SKIPs (exit 0) without a Vulkan device.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <cstring>
#include <iostream>
#include <vector>

namespace {

    using namespace SFT;

    int g_failures = 0;
    bool check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
        return condition;
    }

    // RHI error and graph result messages are `UString`s, which do not convert to `std::string` implicitly.
    template <typename S>
        requires std::same_as<std::remove_cvref_t<S>, SFT::Foundation::UString>
    bool check(bool condition, const S &message) {
        return check(condition, message.cpp_string());
    }

    /// Uploads a pattern into `texture` (from the Undefined layout), copies it back out and compares. Returns true when every byte matches.
    bool round_trip(RHI::RhiDevice &device, RHI::TextureHandle texture, u32 width, u32 height, u32 bytes_per_texel, u8 seed) {
        const u64 size = u64{width} * height * bytes_per_texel;
        std::vector<u8> pattern(size);
        for (u64 i = 0; i < size; ++i) pattern[i] = static_cast<u8>(seed + i * 7);
        auto upload = device.create_buffer(RHI::BufferDesc{.size = size, .usage = RHI::BufferUsage::TransferSrc, .memory = RHI::MemoryLocation::HostUpload, .label = "placed upload"});
        auto readback = device.create_buffer(RHI::BufferDesc{.size = size, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "placed readback"});
        auto encoder = device.create_command_encoder();
        if (!upload || !readback || !encoder) return false;
        bool matched = false;
        if (auto mapped = device.map_buffer(*upload)) {
            std::memcpy(mapped->data(), pattern.data(), size);
            device.unmap_buffer(*upload);
        }
        const RHI::TextureBarrier to_dst{.texture = texture, .src_stage = RHI::PipelineStage::None, .src_access = RHI::AccessFlags::None, .dst_stage = RHI::PipelineStage::Transfer,
                                         .dst_access = RHI::AccessFlags::TransferWrite, .old_layout = RHI::TextureLayout::Undefined, .new_layout = RHI::TextureLayout::TransferDst};
        const RHI::TextureBarrier to_src{.texture = texture, .src_stage = RHI::PipelineStage::Transfer, .src_access = RHI::AccessFlags::TransferWrite, .dst_stage = RHI::PipelineStage::Transfer,
                                         .dst_access = RHI::AccessFlags::TransferRead, .old_layout = RHI::TextureLayout::TransferDst, .new_layout = RHI::TextureLayout::TransferSrc};
        const RHI::BufferTextureCopy region{.texture_extent = {width, height, 1}};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_dst, 1});
        (*encoder)->copy_buffer_to_texture(*upload, texture, region);
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_src, 1});
        (*encoder)->copy_texture_to_buffer(texture, *readback, region);
        auto command_buffer = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{});
        if (command_buffer && fence) {
            const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
            if (device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) {
                (void)device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
                if (auto mapped = device.map_buffer(*readback)) {
                    matched = std::memcmp(mapped->data(), pattern.data(), size) == 0;
                    device.unmap_buffer(*readback);
                }
            }
            device.destroy_fence(*fence);
            device.destroy_command_buffer(*command_buffer);
        }
        device.destroy_buffer(*upload);
        device.destroy_buffer(*readback);
        return matched;
    }

} // namespace

int main() {
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config;
    window_config.title = "PlacedMemoryGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    SFT::Renderer::Renderer renderer;
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "PlacedMemoryGpuTest";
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

    const auto desc_of = [](RHI::Format format, u32 width, u32 height) {
        return RHI::TextureDesc{.format = format, .extent = {width, height, 1}, .usage = RHI::TextureUsage::TransferSrc | RHI::TextureUsage::TransferDst | RHI::TextureUsage::Sampled, .label = "placed"};
    };
    const RHI::TextureDesc color = desc_of(RHI::Format::RGBA8Unorm, 128, 128);   // 4 bytes per texel
    const RHI::TextureDesc single = desc_of(RHI::Format::R32Float, 96, 64);      // a different format and size
    const RHI::TextureDesc members[] = {color, single};

    auto heap = device->create_memory_heap(members, "placed test heap");
    if (!heap) {
        if (heap.error().code == RHI::RhiErrorCode::Unsupported) {
            std::cout << "SKIP: this backend has no placed memory (" << heap.error().message << ")\n";
            return 0;
        }
        check(false, "create the memory heap: " + heap.error().message);
        return 1;
    }
    auto a = device->create_placed_texture(*heap, color);
    auto b = device->create_placed_texture(*heap, single);
    check(a.has_value() && b.has_value() && a->value != b->value, "two textures of different formats and sizes are placed on one heap");
    if (a && b) {
        // Each is used while the other is idle: the first use of each starts from the Undefined layout.
        check(round_trip(*device, *a, 128, 128, 4, 11), "the RGBA8 texture on the heap holds what is written to it");
        check(round_trip(*device, *b, 96, 64, 4, 99), "the R32F texture on the same heap holds what is written to it");
        check(round_trip(*device, *a, 128, 128, 4, 33), "the first texture works again after the second used the memory");
    }

    // A texture larger than the memory the heap holds is refused, with a message that says what to do.
    auto too_big = device->create_placed_texture(*heap, desc_of(RHI::Format::RGBA8Unorm, 4096, 4096));
    check(!too_big.has_value() && too_big.error().code == RHI::RhiErrorCode::InvalidArgument, "a texture that does not fit the heap is refused");
    auto bogus = device->create_placed_texture(RHI::MemoryHeapHandle{}, color);
    check(!bogus.has_value(), "a placement on an invalid heap handle is refused");
    auto empty = device->create_memory_heap({}, "empty");
    check(!empty.has_value(), "a heap with no member descriptions is refused");

    // Textures first, then the heap; creating more afterwards also works.
    if (a) device->destroy_texture(*a);
    if (b) device->destroy_texture(*b);
    auto again = device->create_placed_texture(*heap, color);
    check(again.has_value() && round_trip(*device, *again, 128, 128, 4, 5), "a new texture can take the heap's memory after the others are gone");
    if (again) device->destroy_texture(*again);
    device->destroy_memory_heap(*heap);

    renderer.wait_idle();
    if (g_failures == 0) std::cout << "PlacedMemoryGpuTest: ok\n";
    return g_failures == 0 ? 0 : 1;
}
