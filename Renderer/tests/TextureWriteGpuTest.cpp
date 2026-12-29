// Checks RhiDevice::write_texture: a texture's first contents are staged and copied on the transfer queue without the caller waiting, and every later
// submission sees them. Writes a two-mip texture through the queued path, reads both mips back and compares them with what was written, then writes and
// destroys a texture straight away (the destroy has to wait for the copy). SKIPs (exit 0) where the device has no second queue family. Run it with
// VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation (and VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT) to check the cross-queue
// synchronization too.

#include <Async/Async.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <array>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {

    using namespace SFT;

    int failures = 0;

    bool check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++failures;
        }
        return condition;
    }

    std::vector<u8> read_mip(RHI::RhiDevice &device, RHI::TextureHandle texture, u32 mip, u32 width, u32 height) {
        const u64 row_pitch = ((static_cast<u64>(width) * 4 + 255u) / 256u) * 256u;
        auto buffer = device.create_buffer(RHI::BufferDesc{.size = row_pitch * height, .usage = RHI::BufferUsage::TransferDst,
                                                           .memory = RHI::MemoryLocation::HostReadback, .label = "texture write readback"});
        auto encoder = device.create_command_encoder(RHI::CommandEncoderDesc{.label = "texture write readback"});
        if (!buffer || !encoder) return {};
        const RHI::TextureBarrier to_transfer{.texture = texture,
                                              .src_stage = RHI::PipelineStage::AllCommands,
                                              .src_access = RHI::AccessFlags::MemoryRead,
                                              .dst_stage = RHI::PipelineStage::Transfer,
                                              .dst_access = RHI::AccessFlags::TransferRead,
                                              .old_layout = RHI::TextureLayout::ShaderReadOnly,
                                              .new_layout = RHI::TextureLayout::TransferSrc,
                                              .range = RHI::TextureSubresourceRange{.base_mip_level = mip, .mip_level_count = 1}};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
        (*encoder)->copy_texture_to_buffer(texture, *buffer,
                                           RHI::BufferTextureCopy{.buffer_offset = 0,
                                                                  .buffer_row_length = static_cast<u32>(row_pitch / 4),
                                                                  .buffer_image_height = height,
                                                                  .mip_level = mip,
                                                                  .base_array_layer = 0,
                                                                  .array_layer_count = 1,
                                                                  .texture_offset = {0, 0, 0},
                                                                  .texture_extent = {width, height, 1}});
        auto command_buffer = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{.label = "texture write fence"});
        if (!command_buffer || !fence) return {};
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        if (!device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) return {};
        auto waited = device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        if (!waited || !*waited) return {};
        auto mapped = device.map_buffer(*buffer);
        if (!mapped) return {};
        std::vector<u8> out;
        for (u32 y = 0; y < height; ++y) {
            const auto *row = reinterpret_cast<const u8 *>(mapped->data()) + y * row_pitch;
            out.insert(out.end(), row, row + static_cast<usize>(width) * 4);
        }
        device.unmap_buffer(*buffer);
        device.destroy_fence(*fence);
        device.destroy_command_buffer(*command_buffer);
        device.destroy_buffer(*buffer);
        return out;
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    SFT::WindowManager::WindowManager window_manager; // outlives the renderer
    auto renderer_owner = std::make_unique<SFT::Renderer::Renderer>();
    SFT::Renderer::Renderer &renderer = *renderer_owner;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "TextureWriteGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<SFT::WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    auto initialized = window_manager.with_window(*window_id, [&](SFT::WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "TextureWriteGpuTest";
        info.window = &window;
        return static_cast<bool>(renderer.initialize(info));
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device\n";
        return 0;
    }
    RHI::RhiDevice &device = *renderer.rhi_device();
    const std::array<RHI::QueueClass, 2> classes{RHI::QueueClass::Graphics, RHI::QueueClass::Transfer};
    const auto make_texture = [&](u32 width, u32 height, u32 mips) {
        return device.create_texture(RHI::TextureDesc{.dimension = RHI::TextureDimension::Dim2D,
                                                      .format = RHI::Format::RGBA8Unorm,
                                                      .extent = {width, height, 1},
                                                      .mip_levels = mips,
                                                      .samples = RHI::SampleCount::X1,
                                                      .usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferDst | RHI::TextureUsage::TransferSrc,
                                                      .concurrent_queue_classes = std::span<const RHI::QueueClass>{classes},
                                                      .label = "queued write texture"});
    };

    constexpr u32 kWidth = 64, kHeight = 32;
    std::vector<u8> mip0(kWidth * kHeight * 4), mip1(kWidth / 2 * kHeight / 2 * 4);
    for (usize i = 0; i < mip0.size(); ++i) mip0[i] = static_cast<u8>((i * 7 + 3) & 0xFF);
    for (usize i = 0; i < mip1.size(); ++i) mip1[i] = static_cast<u8>((i * 13 + 5) & 0xFF);

    auto texture = make_texture(kWidth, kHeight, 2);
    if (!check(texture.has_value(), "create the texture")) return 1;
    const RHI::TextureWrite writes[2] = {
        {.mip_level = 0, .extent = {kWidth, kHeight, 1}, .data = std::as_bytes(std::span<const u8>{mip0})},
        {.mip_level = 1, .extent = {kWidth / 2, kHeight / 2, 1}, .data = std::as_bytes(std::span<const u8>{mip1})},
    };
    const RHI::RhiResult queued = device.write_texture(*texture, std::span<const RHI::TextureWrite>{writes, 2});
    if (!queued) {
        if (queued.error().code == RHI::RhiErrorCode::Unsupported) {
            std::cout << "SKIP: the device has no separate queue family for texture writes (" << queued.error().message << ")\n";
            return 0;
        }
        check(false, "write_texture failed");
        return 1;
    }
    const std::vector<u8> read0 = read_mip(device, *texture, 0, kWidth, kHeight);
    const std::vector<u8> read1 = read_mip(device, *texture, 1, kWidth / 2, kHeight / 2);
    check(read0 == mip0, "mip 0 read back differs from what was written");
    check(read1 == mip1, "mip 1 read back differs from what was written");
    device.destroy_texture(*texture);

    // Write and destroy at once: the destroy waits for the copy that is still writing the image.
    for (int i = 0; i < 20; ++i) {
        auto quick = make_texture(kWidth, kHeight, 1);
        if (!check(quick.has_value(), "create a texture to destroy right after a write")) break;
        const RHI::TextureWrite one{.mip_level = 0, .extent = {kWidth, kHeight, 1}, .data = std::as_bytes(std::span<const u8>{mip0})};
        check(static_cast<bool>(device.write_texture(*quick, std::span<const RHI::TextureWrite>{&one, 1})), "queue a write");
        device.destroy_texture(*quick);
    }
    device.wait_idle();
    if (failures == 0) std::cout << "TextureWriteGpuTest passed\n";
    return failures == 0 ? 0 : 1;
}
