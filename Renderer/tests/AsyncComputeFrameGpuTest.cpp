// Renders the same lit scene with ambient occlusion twice, once with every pass on the graphics queue and once with the GTAO passes on the async
// compute queue, and requires the same pixels. Also requires that the second run really moved passes to the compute queue (it SKIPs, exit 0,
// without a Vulkan device or without a separate compute queue family). Run it with VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation to check the
// cross-queue synchronisation as well.

#include <Async/Async.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <optional>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    constexpr u32 kSize = 256;

    struct RunResult {
        bool skipped = false;
        bool failed = false;
        u32 async_passes = 0;
        bool async_available = false;
        std::vector<u8> pixels;
    };

    void make_plane(std::vector<GeometryVertex> &vertices, std::vector<u32> &indices) {
        const glm::vec3 positions[4] = {{-1, 0, 1}, {1, 0, 1}, {1, 0, -1}, {-1, 0, -1}};
        vertices.clear();
        for (const glm::vec3 &p : positions) {
            GeometryVertex v{};
            v.position = p;
            v.normal = {0, 1, 0};
            v.uv = {(p.x + 1.0f) * 0.5f, (1.0f - p.z) * 0.5f};
            v.tangent = {1, 0, 0, 1};
            vertices.push_back(v);
        }
        indices = {0, 1, 2, 0, 2, 3};
    }

    std::vector<u8> read_back(SFT::Renderer::Renderer &renderer, OffscreenRenderTargetHandle target) {
        RHI::RhiDevice *device = renderer.rhi_device();
        const TextureResource *resource = renderer.texture(renderer.offscreen_render_target_texture(target));
        if (device == nullptr || resource == nullptr) return {};
        const u32 texel_bytes = resource->format == RHI::Format::RGBA16Float ? 8u : 4u;
        const u64 row_pitch = ((static_cast<u64>(resource->width) * texel_bytes + 255u) / 256u) * 256u;
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = row_pitch * resource->height,
                                                            .usage = RHI::BufferUsage::TransferDst,
                                                            .memory = RHI::MemoryLocation::HostReadback,
                                                            .label = "async compute test readback"});
        if (!buffer) return {};
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "async compute test readback"});
        if (!encoder) return {};
        RHI::TextureBarrier to_transfer{
            .texture = resource->texture,
            .src_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader,
            .src_access = RHI::AccessFlags::ShaderRead,
            .dst_stage = RHI::PipelineStage::Transfer,
            .dst_access = RHI::AccessFlags::TransferRead,
            .old_layout = RHI::TextureLayout::ShaderReadOnly,
            .new_layout = RHI::TextureLayout::TransferSrc,
        };
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
        (*encoder)->copy_texture_to_buffer(resource->texture, *buffer,
                                           RHI::BufferTextureCopy{.buffer_offset = 0,
                                                                  .buffer_row_length = static_cast<u32>(row_pitch / texel_bytes),
                                                                  .buffer_image_height = resource->height,
                                                                  .mip_level = 0,
                                                                  .base_array_layer = 0,
                                                                  .array_layer_count = 1,
                                                                  .texture_offset = {0, 0, 0},
                                                                  .texture_extent = {resource->width, resource->height, 1}});
        auto command_buffer = (*encoder)->finish();
        if (!command_buffer) return {};
        auto fence = device->create_fence(RHI::FenceDesc{.label = "async compute test fence"});
        if (!fence) return {};
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        if (!device->submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1},
                                            .fence = *fence,
                                            .flags = RHI::SubmitFlags::OneShot,
                                            .label = "async compute test readback"})) {
            return {};
        }
        auto waited = device->wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        if (!waited || !*waited) return {};
        auto mapped = device->map_buffer(*buffer);
        if (!mapped) return {};
        std::vector<u8> out;
        out.reserve(static_cast<usize>(resource->width) * resource->height * texel_bytes);
        for (u32 y = 0; y < resource->height; ++y) {
            const auto *row = reinterpret_cast<const u8 *>(mapped->data()) + y * row_pitch;
            out.insert(out.end(), row, row + static_cast<usize>(resource->width) * texel_bytes);
        }
        device->unmap_buffer(*buffer);
        device->destroy_fence(*fence);
        device->destroy_command_buffer(*command_buffer);
        device->destroy_buffer(*buffer);
        return out;
    }

    RunResult run(bool async, int frames) {
        RunResult result;
        // The window manager outlives the renderer: the renderer's destructor destroys the swapchain, which needs the window.
        SFT::WindowManager::WindowManager window_manager;
        auto renderer_owner = std::make_unique<SFT::Renderer::Renderer>();
        SFT::Renderer::Renderer &renderer = *renderer_owner;
        SFT::WindowManager::WindowConfig window_config{};
        window_config.title = "AsyncComputeFrameGpuTest";
        window_config.extent = {kSize, kSize};
        window_config.visible = false;
        window_config.graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
        auto window_id = window_manager.spawn_window<SFT::WindowManager::SDL3::SDL3Window>(window_config);
        if (!window_id) {
            result.skipped = true;
            return result;
        }
        Core::RenderSurfaceHandle surface{};
        auto initialized = window_manager.with_window(*window_id, [&](SFT::WindowManager::Window &window) {
            Core::RendererCreateInfo info{};
            info.backend = RHI::BackendType::Vulkan;
            info.app_name = "AsyncComputeFrameGpuTest";
            info.window = &window;
            info.features.prefer_async_compute = async;
            auto s = renderer.initialize(info);
            if (!s) return false;
            surface = *s;
            return true;
        });
        if (!initialized || !*initialized) {
            result.skipped = true;
            return result;
        }
        result.async_available = renderer.rhi_device()->is_enabled(RHI::Feature::AsyncCompute);
        if (async) {
            const RHI::RhiDevice &device = *renderer.rhi_device();
            std::cout << "enabled: push descriptors=" << device.is_enabled(RHI::Feature::PushDescriptors)
                      << " sampler min/max=" << device.is_enabled(RHI::Feature::SamplerFilterMinMax)
                      << " shader float16=" << device.is_enabled(RHI::Feature::ShaderFloat16)
                      << " storage image extended formats=" << device.is_enabled(RHI::Feature::StorageImageExtendedFormats) << '\n';
        }

        auto target = renderer.create_offscreen_render_target(OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "async test target"});
        if (!target) {
            result.failed = true;
            return result;
        }
        std::vector<GeometryVertex> vertices;
        std::vector<u32> indices;
        make_plane(vertices, indices);
        namespace D = SFT::Renderer::Displacement;
        DisplacedMaterialDesc material_desc{};
        material_desc.heights = std::vector<f32>(16 * 16, 0.5f);
        material_desc.width = 16;
        material_desc.height = 16;
        material_desc.tier = D::HardwareTier::High;
        material_desc.request.desired_algorithm = D::HeightfieldAlgorithm::NormalOnly;
        material_desc.request.desired_depth = D::DepthPolicy::BaseSurface;
        material_desc.height_scale = 0.0f;
        material_desc.reference_height = 1.0f;
        material_desc.tile_size = {2.0f, 2.0f};
        material_desc.base_color = {0.55f, 0.6f, 0.65f, 1.0f};
        material_desc.label = "async test plane";
        auto displaced = renderer.create_displaced_material(material_desc);
        auto mesh = displaced ? renderer.create_displaced_mesh(*displaced, vertices, indices, "async test plane")
                              : Core::RendererExpected<MeshHandle>{std::unexpected(displaced.error())};
        if (!mesh) {
            result.failed = true;
            return result;
        }
        SceneRenderable plane{};
        plane.mesh = *mesh;
        plane.material = displaced->instance;
        plane.stable_id = 1;
        plane.cull_mode = RHI::CullMode::None;
        plane.world_transform = glm::mat4{1.0f};

        RenderFrameDesc desc{};
        desc.surface = surface;
        desc.offscreen_target = *target;
        desc.frame.framebuffer_width = kSize;
        desc.frame.framebuffer_height = kSize;
        desc.view.camera.world_position = {0.0f, 1.1f, 2.0f};
        desc.view.camera.view = glm::lookAt(desc.view.camera.world_position, glm::vec3{0, 0, 0.1f}, glm::vec3{0, 1, 0});
        desc.view.camera.projection = glm::perspectiveRH_ZO(glm::radians(50.0f), 1.0f, 0.05f, 50.0f);
        desc.view.camera.previous_view_projection = desc.view.camera.projection * desc.view.camera.view;
        desc.view.lighting.sun.direction = glm::normalize(glm::vec3{-0.6f, -0.5f, -0.4f});
        desc.view.lighting.sun.radiance = {3.0f, 2.9f, 2.7f};
        desc.view.renderables = std::span<const SceneRenderable>{&plane, 1};
        desc.view.render_graph.frame.execution_mode = SFT::RenderSettings::ExecutionMode::WaitForCompletion;
        desc.view.render_graph.frame.ambient_occlusion.enabled = true;
        desc.view.render_graph.frame.shadows.enabled = true;
        desc.view.render_graph.frame.reflections.screen_space = true;
        for (int i = 0; i < frames; ++i) {
            desc.frame.frame_index = static_cast<u64>(i);
            if (Core::RendererResult r = renderer.render_frame(desc); !r) {
                std::cerr << "render_frame failed: " << r.error().message << '\n';
                result.failed = true;
                return result;
            }
        }
        renderer.wait_idle();
        result.async_passes = renderer.last_frame_async_compute_passes();
        result.pixels = read_back(renderer, *target);
        renderer.wait_idle();
        return result;
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    constexpr int kFrames = 6;

    const RunResult reference = run(false, kFrames);
    if (reference.skipped) {
        std::cout << "SKIP: no Vulkan device or window\n";
        return 0;
    }
    if (reference.failed || reference.pixels.empty()) {
        std::cerr << "FAILED: the graphics-queue reference run did not produce an image\n";
        return 1;
    }
    if (reference.async_passes != 0) {
        std::cerr << "FAILED: passes ran on the compute queue although async compute was off\n";
        return 1;
    }
    if (!reference.async_available) {
        std::cout << "SKIP: the device has no separate compute queue family\n";
        return 0;
    }

    // Two graphics-queue runs: how much the image changes with nothing split (the noise floor the comparison below is held to).
    const RunResult repeat = run(false, kFrames);
    usize noise = 0;
    if (repeat.pixels.size() == reference.pixels.size()) {
        for (usize i = 0; i < repeat.pixels.size(); ++i) {
            if (std::abs(static_cast<int>(repeat.pixels[i]) - static_cast<int>(reference.pixels[i])) > 1) ++noise;
        }
    }
    std::cout << "graphics-only run against graphics-only run: " << noise << " bytes differ by more than 1\n";

    const RunResult split = run(true, kFrames);
    if (split.skipped || split.failed || split.pixels.empty()) {
        std::cerr << "FAILED: the async compute run did not produce an image\n";
        return 1;
    }
    std::cout << "passes on the compute queue: " << split.async_passes << '\n';
    // STURDY_TEST_DUMP=<file> writes the async frame's raw pixels, to compare two processes (for example R16F against R32F GTAO depth).
    if (const char *dump = std::getenv("STURDY_TEST_DUMP"); dump != nullptr && dump[0] != '\0') {
        if (FILE *file = std::fopen(dump, "wb")) {
            std::fwrite(split.pixels.data(), 1, split.pixels.size(), file);
            std::fclose(file);
        }
    }
    bool passed = true;
    if (split.async_passes == 0) {
        std::cerr << "FAILED: no pass ran on the compute queue\n";
        passed = false;
    }
    if (split.pixels.size() != reference.pixels.size()) {
        std::cerr << "FAILED: the two images differ in size\n";
        return 1;
    }
    usize differing = 0;
    int largest = 0;
    for (usize i = 0; i < split.pixels.size(); ++i) {
        const int difference = std::abs(static_cast<int>(split.pixels[i]) - static_cast<int>(reference.pixels[i]));
        largest = std::max(largest, difference);
        if (difference > 1) ++differing;
    }
    std::cout << "bytes differing by more than 1: " << differing << " of " << split.pixels.size() << " (largest difference " << largest << ")\n";
    // Two runs of the same graphics-only frame already differ in a couple of hundred bytes on some launches (and in none on others), so the split frame is
    // held to that plus 0.2% of the image: a wrong ordering or a missing barrier changes a lot more than that.
    if (differing > noise + split.pixels.size() / 500) {
        std::cerr << "FAILED: the async compute frame does not match the graphics-queue frame\n";
        passed = false;
    }
    if (passed) std::cout << "AsyncComputeFrameGpuTest passed\n";
    return passed ? 0 : 1;
}
