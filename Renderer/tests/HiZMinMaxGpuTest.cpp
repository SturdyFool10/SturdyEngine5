// Builds the Hi-Z pyramid twice from the same frames, once with the four-load shader and once with the max-reduction sampler (hiz_build_minmax.slang), and
// requires every texel of every mip to match exactly: the occlusion test culls with these values, so a mip that is too small would hide geometry that is
// visible. SKIPs (exit 0) without a Vulkan device or a device without sampler min/max reduction. Run it with VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
// to check the sampler and the bindings as well.

#include <Async/Async.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    constexpr u32 kSize = 256;

    struct Pyramid {
        bool skipped = false;
        bool failed = false;
        bool minmax_built = false;
        std::vector<std::vector<f32>> mips;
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

    bool read_mips(SFT::Renderer::Renderer &renderer, const SFT::Renderer::Renderer::HiZDiagnostics &info, std::vector<std::vector<f32>> &out) {
        RHI::RhiDevice *device = renderer.rhi_device();
        if (device == nullptr) return false;
        Core::Extent2D extent = info.base_extent;
        for (u32 mip = 0; mip < info.mip_levels; ++mip) {
            const u64 row_pitch = ((static_cast<u64>(extent.x) * 4 + 255u) / 256u) * 256u;
            auto buffer = device->create_buffer(RHI::BufferDesc{.size = row_pitch * extent.y,
                                                                .usage = RHI::BufferUsage::TransferDst,
                                                                .memory = RHI::MemoryLocation::HostReadback,
                                                                .label = "hiz test readback"});
            if (!buffer) return false;
            auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "hiz test readback"});
            if (!encoder) return false;
            const RHI::TextureBarrier to_transfer{
                .texture = info.texture,
                .src_stage = RHI::PipelineStage::ComputeShader,
                .src_access = RHI::AccessFlags::ShaderRead,
                .dst_stage = RHI::PipelineStage::Transfer,
                .dst_access = RHI::AccessFlags::TransferRead,
                .old_layout = RHI::TextureLayout::ShaderReadOnly,
                .new_layout = RHI::TextureLayout::TransferSrc,
                .range = RHI::TextureSubresourceRange{.base_mip_level = mip, .mip_level_count = 1},
            };
            (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
            (*encoder)->copy_texture_to_buffer(info.texture, *buffer,
                                               RHI::BufferTextureCopy{.buffer_offset = 0,
                                                                      .buffer_row_length = static_cast<u32>(row_pitch / 4),
                                                                      .buffer_image_height = extent.y,
                                                                      .mip_level = mip,
                                                                      .base_array_layer = 0,
                                                                      .array_layer_count = 1,
                                                                      .texture_offset = {0, 0, 0},
                                                                      .texture_extent = {extent.x, extent.y, 1}});
            RHI::TextureBarrier back = to_transfer;
            std::swap(back.src_stage, back.dst_stage);
            std::swap(back.src_access, back.dst_access);
            std::swap(back.old_layout, back.new_layout);
            (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&back, 1});
            auto command_buffer = (*encoder)->finish();
            auto fence = device->create_fence(RHI::FenceDesc{.label = "hiz test fence"});
            if (!command_buffer || !fence) return false;
            const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
            if (!device->submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1},
                                                .fence = *fence,
                                                .flags = RHI::SubmitFlags::OneShot,
                                                .label = "hiz test readback"})) {
                return false;
            }
            auto waited = device->wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
            if (!waited || !*waited) return false;
            auto mapped = device->map_buffer(*buffer);
            if (!mapped) return false;
            std::vector<f32> texels;
            texels.reserve(static_cast<usize>(extent.x) * extent.y);
            for (u32 y = 0; y < extent.y; ++y) {
                const auto *row = reinterpret_cast<const f32 *>(reinterpret_cast<const u8 *>(mapped->data()) + y * row_pitch);
                texels.insert(texels.end(), row, row + extent.x);
            }
            out.push_back(std::move(texels));
            device->unmap_buffer(*buffer);
            device->destroy_fence(*fence);
            device->destroy_command_buffer(*command_buffer);
            device->destroy_buffer(*buffer);
            extent = glm::max(extent / 2u, Core::Extent2D{1u, 1u});
        }
        return true;
    }

    Pyramid run(bool minmax) {
        Pyramid result;
        // The build path is chosen when the renderer creates its pipelines, so the switch is set before it exists.
#if defined(_WIN32)
        _putenv_s("STURDY_HIZ_MINMAX", minmax ? "1" : "0");
#else
        setenv("STURDY_HIZ_MINMAX", minmax ? "1" : "0", 1);
#endif
        SFT::WindowManager::WindowManager window_manager; // outlives the renderer
        auto renderer_owner = std::make_unique<SFT::Renderer::Renderer>();
        SFT::Renderer::Renderer &renderer = *renderer_owner;
        SFT::WindowManager::WindowConfig window_config{};
        window_config.title = "HiZMinMaxGpuTest";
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
            info.app_name = "HiZMinMaxGpuTest";
            info.window = &window;
            auto s = renderer.initialize(info);
            if (!s) return false;
            surface = *s;
            return true;
        });
        if (!initialized || !*initialized || !renderer.rhi_device()->is_enabled(RHI::Feature::SamplerFilterMinMax)) {
            result.skipped = true;
            return result;
        }
        auto target = renderer.create_offscreen_render_target(OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "hiz test target"});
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
        material_desc.label = "hiz test plane";
        auto displaced = renderer.create_displaced_material(material_desc);
        auto mesh = displaced ? renderer.create_displaced_mesh(*displaced, vertices, indices, "hiz test plane")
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
        for (int i = 0; i < 3; ++i) {
            desc.frame.frame_index = static_cast<u64>(i);
            if (Core::RendererResult r = renderer.render_frame(desc); !r) {
                std::cerr << "render_frame failed: " << r.error().message << '\n';
                result.failed = true;
                return result;
            }
        }
        renderer.wait_idle();
        const auto info = renderer.hiz_diagnostics(surface);
        if (!info) {
            result.failed = true;
            return result;
        }
        result.minmax_built = info->built_with_minmax_sampler;
        if (!read_mips(renderer, *info, result.mips)) {
            result.failed = true;
        }
        renderer.wait_idle();
        return result;
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    const Pyramid loads = run(false);
    if (loads.skipped) {
        std::cout << "SKIP: no Vulkan device, window or sampler min/max reduction\n";
        return 0;
    }
    if (loads.failed || loads.mips.empty() || loads.minmax_built) {
        std::cerr << "FAILED: the four-load reference did not build (or used the sampler)\n";
        return 1;
    }
    const Pyramid sampled = run(true);
    if (sampled.skipped || sampled.failed || sampled.mips.size() != loads.mips.size()) {
        std::cerr << "FAILED: the min/max build did not produce a pyramid\n";
        return 1;
    }
    if (!sampled.minmax_built) {
        std::cerr << "FAILED: the max-reduction pipeline was not used\n";
        return 1;
    }
    bool passed = true;
    usize texels = 0;
    for (usize mip = 0; mip < loads.mips.size(); ++mip) {
        usize different = 0;
        for (usize i = 0; i < loads.mips[mip].size(); ++i) {
            ++texels;
            if (std::memcmp(&loads.mips[mip][i], &sampled.mips[mip][i], sizeof(f32)) != 0) ++different;
        }
        if (different != 0) {
            std::cerr << "FAILED: mip " << mip << " differs in " << different << " of " << loads.mips[mip].size() << " texels\n";
            passed = false;
        }
    }
    std::cout << "compared " << loads.mips.size() << " mips, " << texels << " texels\n";
    if (passed) std::cout << "HiZMinMaxGpuTest passed\n";
    return passed ? 0 : 1;
}
