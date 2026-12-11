// A live 3D view inside a UI: `UI::SceneViewport` renders a lit scene from its own camera into an off-screen target that a UI image element shows;
// the target follows the element's size. The UI is then drawn into the main target and its pixels are read back.
// SKIPs (exit 0) without a Vulkan device.

#include <Async/Async.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/UI/SceneViewport.hpp>
#include <Renderer/UI/UI.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <filesystem>
#include <iostream>

#include <glm/gtc/matrix_transform.hpp>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    int g_failures = 0;
    constexpr u32 kSize = 256;

    bool check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
        return condition;
    }

    struct Image {
        std::vector<u8> rgb;
        [[nodiscard]] const u8 *at(u32 x, u32 y) const { return &rgb[(static_cast<usize>(y) * kSize + x) * 3]; }
        [[nodiscard]] std::string describe(u32 x, u32 y) const {
            const u8 *p = at(x, y);
            return std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]);
        }
    };

    struct Harness {
        SFT::Renderer::Renderer renderer;
        Core::RenderSurfaceHandle surface{};
        OffscreenRenderTargetHandle target{};
        u64 frame = 0;
    };

    bool read_back(Harness &h, Image &image) {
        RHI::RhiDevice *device = h.renderer.rhi_device();
        const TextureResource *resource = h.renderer.texture(h.renderer.offscreen_render_target_texture(h.target));
        if (device == nullptr || resource == nullptr) return false;
        const u64 row_pitch = ((static_cast<u64>(kSize) * 4u + 255u) / 256u) * 256u;
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = row_pitch * kSize, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "viewport readback"});
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "viewport readback"});
        if (!buffer || !encoder) return false;
        RHI::TextureBarrier to_transfer{.texture = resource->texture, .src_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader, .src_access = RHI::AccessFlags::ShaderRead,
                                        .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferRead, .old_layout = RHI::TextureLayout::ShaderReadOnly, .new_layout = RHI::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
        (*encoder)->copy_texture_to_buffer(resource->texture, *buffer,
                                           RHI::BufferTextureCopy{.buffer_offset = 0, .buffer_row_length = static_cast<u32>(row_pitch / 4u), .buffer_image_height = kSize, .mip_level = 0,
                                                                  .base_array_layer = 0, .array_layer_count = 1, .texture_offset = {0, 0, 0}, .texture_extent = {kSize, kSize, 1}});
        RHI::TextureBarrier back{.texture = resource->texture, .src_stage = RHI::PipelineStage::Transfer, .src_access = RHI::AccessFlags::TransferRead,
                                 .dst_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader, .dst_access = RHI::AccessFlags::ShaderRead,
                                 .old_layout = RHI::TextureLayout::TransferSrc, .new_layout = RHI::TextureLayout::ShaderReadOnly};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&back, 1});
        auto command_buffer = (*encoder)->finish();
        auto fence = device->create_fence(RHI::FenceDesc{.label = "viewport readback fence"});
        if (!command_buffer || !fence) return false;
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        if (!device->submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence, .flags = RHI::SubmitFlags::OneShot})) return false;
        auto waited = device->wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        if (!waited || !*waited) return false;
        auto mapped = device->map_buffer(*buffer);
        if (!mapped) return false;
        image.rgb.assign(static_cast<usize>(kSize) * kSize * 3, 0);
        for (u32 y = 0; y < kSize; ++y) {
            const auto *row = reinterpret_cast<const u8 *>(mapped->data()) + y * row_pitch;
            for (u32 x = 0; x < kSize; ++x) {
                u8 *dst = &image.rgb[(static_cast<usize>(y) * kSize + x) * 3];
                dst[0] = row[x * 4 + 2];
                dst[1] = row[x * 4 + 1];
                dst[2] = row[x * 4 + 0];
            }
        }
        device->unmap_buffer(*buffer);
        device->destroy_fence(*fence);
        device->destroy_command_buffer(*command_buffer);
        device->destroy_buffer(*buffer);
        return true;
    }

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

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    auto owner = std::make_unique<Harness>();
    Harness &h = *owner;

    SFT::WindowManager::WindowManager window_manager;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "UiSceneViewportGpuTest";
    window_config.extent = {kSize, kSize};
    window_config.visible = false;
    window_config.graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<SFT::WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](SFT::WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "UiSceneViewportGpuTest";
        info.window = &window;
        auto surface = h.renderer.initialize(info);
        if (!surface) {
            skip_reason = surface.error().message;
            return false;
        }
        h.surface = *surface;
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    auto target = h.renderer.create_offscreen_render_target(OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "ui viewport main target"});
    if (!target) {
        std::cerr << "FAILED: off-screen target: " << target.error().message << '\n';
        return 1;
    }
    h.target = *target;

    // The scene: a lit plane standing up, seen head on.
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
    material_desc.base_color = {0.9f, 0.5f, 0.1f, 1.0f};
    material_desc.label = "model";
    auto displaced = h.renderer.create_displaced_material(material_desc);
    auto mesh = displaced ? h.renderer.create_displaced_mesh(*displaced, vertices, indices, "model") : Core::RendererExpected<MeshHandle>{std::unexpected(displaced.error())};
    if (!mesh) {
        std::cerr << "FAILED: scene setup: " << mesh.error().message << '\n';
        return 1;
    }
    SceneRenderable model{};
    model.mesh = *mesh;
    model.material = displaced->instance;
    model.stable_id = 1;
    model.cull_mode = RHI::CullMode::None;
    model.casts_shadows = false;
    model.world_transform = glm::rotate(glm::mat4{1.0f}, glm::radians(90.0f), glm::vec3{1, 0, 0}) * glm::scale(glm::mat4{1.0f}, glm::vec3{0.6f});
    RenderViewDesc view{};
    view.camera.world_position = {0.0f, 0.0f, 3.0f};
    view.camera.view = glm::lookAt(view.camera.world_position, glm::vec3{0, 0, 0}, glm::vec3{0, 1, 0});
    view.camera.projection = glm::perspectiveRH_ZO(glm::radians(50.0f), 1.0f, 0.05f, 50.0f);
    view.camera.previous_view_projection = view.camera.projection * view.camera.view;
    view.lighting.sun.direction = glm::normalize(glm::vec3{-0.3f, -0.3f, -1.0f});
    view.lighting.sun.radiance = {3.0f, 2.9f, 2.7f};
    view.renderables = std::span<const SceneRenderable>{&model, 1};
    view.render_graph.frame.execution_mode = SFT::RenderSettings::ExecutionMode::WaitForCompletion;
    view.render_graph.frame.bloom.enabled = false;
    view.render_graph.frame.shadows.enabled = false;

    UI::UiSurface ui;
    if (!ui.ensure_ready(*h.renderer.rhi_device(), RHI::Format::BGRA8UnormSrgb)) {
        std::cerr << "FAILED: UI surface could not be created\n";
        return 1;
    }

    UI::SceneViewport viewport(h.renderer, h.surface, UI::SceneViewportOptions{.label = "model preview"});
    check(!viewport.ready() && !viewport.texture().is_valid(), "a viewport has no target until it is sized");
    check(viewport.ensure({128, 128}) && viewport.ready() && viewport.extent().x == 128, "the viewport target is created at the element's size");
    check(!viewport.ensure({0, 64}), "a zero-sized element has no viewport");

    const auto draw_ui = [&](u32 width, u32 height) -> bool {
        UI::Context &ctx = ui.begin_frame({static_cast<f32>(kSize), static_cast<f32>(kSize)}, 1.0f / 60.0f);
        {
            // The element scopes must close before the frame is finished.
            auto root = ctx.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(static_cast<f32>(kSize)), UI::SizingAxis::fixed(static_cast<f32>(kSize))}});
            ctx.image(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(static_cast<f32>(width)), UI::SizingAxis::fixed(static_cast<f32>(height))}}, viewport.texture());
        }
        RenderFrameDesc desc{};
        desc.surface = h.surface;
        desc.offscreen_target = h.target;
        desc.frame.framebuffer_width = kSize;
        desc.frame.framebuffer_height = kSize;
        desc.frame.frame_index = 1000 + h.frame++;
        desc.view.render_graph.render_scene = false;
        desc.view.render_graph.frame.tone_mapping.enabled = false;
        desc.view.render_graph.frame.bloom.enabled = false;
        desc.view.render_graph.frame.execution_mode = SFT::RenderSettings::ExecutionMode::WaitForCompletion;
        desc.view.render_graph.overlay_passes.push_back(ui.finish_overlay(&h.renderer));
        if (Core::RendererResult r = h.renderer.render_frame(desc); !r) {
            std::cerr << "render_frame failed: " << r.error().message << '\n';
            return false;
        }
        h.renderer.wait_idle();
        return true;
    };

    // The 3D view is rendered, then the UI that shows it.
    for (int i = 0; i < 2; ++i) check(viewport.render(view, 10 + i).has_value(), "the viewport renders a scene frame");
    h.renderer.wait_idle();
    check(draw_ui(128, 128) && draw_ui(128, 128), "the UI frame that shows the viewport renders");
    Image image;
    check(read_back(h, image), "read the UI frame back");
    const u8 *model_pixel = image.at(64, 64); // the plane's center
    const u8 *corner = image.at(3, 3);       // the viewport's background
    const u8 *outside = image.at(200, 200);  // not part of the image element
    check(model_pixel[0] > 90 && model_pixel[0] > model_pixel[2] + 20, "the model is visible inside the UI element (orange-ish): " + image.describe(64, 64));
    check(std::abs(int(corner[0]) - int(model_pixel[0])) + std::abs(int(corner[1]) - int(model_pixel[1])) + std::abs(int(corner[2]) - int(model_pixel[2])) > 40,
          "the viewport background differs from the model: " + image.describe(3, 3) + " vs " + image.describe(64, 64));
    check(std::abs(int(outside[0]) - int(model_pixel[0])) > 20 || std::abs(int(outside[2]) - int(model_pixel[2])) > 20, "outside the element is the UI's own background: " + image.describe(200, 200));

    // The element shrinks: the target follows, and the view still renders into it.
    check(viewport.ensure({64, 64}) && viewport.extent().x == 64 && viewport.extent().y == 64, "the viewport target resizes with the element");
    check(viewport.render(view, 20).has_value() && viewport.render(view, 21).has_value(), "the resized viewport renders");
    h.renderer.wait_idle();
    check(draw_ui(64, 64) && draw_ui(64, 64) && read_back(h, image), "the UI shows the resized viewport");
    const u8 *small_model = image.at(32, 32);
    check(small_model[0] > 90 && small_model[0] > small_model[2] + 20, "the resized view shows the model: " + image.describe(32, 32));
    check(image.at(100, 100)[0] != small_model[0] || image.at(100, 100)[2] != small_model[2], "pixels beyond the smaller element are no longer the view: " + image.describe(100, 100));

    // Queued instead of rendered: the UI frame itself renders the 3D view first. Move the view's camera-independent result (a cleared target) by
    // first clearing the viewport with an empty scene, then queueing the model view and drawing only the UI.
    {
        RenderViewDesc empty = view;
        empty.renderables = {};
        check(viewport.render(empty, 30).has_value() && viewport.render(empty, 31).has_value(), "the viewport renders an empty scene");
        h.renderer.wait_idle();
        check(draw_ui(64, 64) && read_back(h, image), "the UI shows the empty view");
        const u8 *before = image.at(32, 32);
        const bool empty_has_no_model = !(before[0] > 90 && before[0] > before[2] + 20);
        check(empty_has_no_model, "the emptied view does not show the model: " + image.describe(32, 32));

        check(viewport.queue(view, 40) && viewport.queue(view, 41) && h.renderer.queued_view_count() == 2, "two views are queued");
        check(draw_ui(64, 64) && h.renderer.queued_view_count() == 0, "the UI frame renders the queued views first");
        check(draw_ui(64, 64) && read_back(h, image), "the UI frame after them shows the model");
        const u8 *after = image.at(32, 32);
        check(after[0] > 90 && after[0] > after[2] + 20, "the queued view's model is visible without a separate render call: " + image.describe(32, 32));
        UI::SceneViewport detached(h.renderer, h.surface);
        check(!detached.queue(view, 50) && h.renderer.queued_view_count() == 0, "a viewport without a target queues nothing");
    }

    viewport.release();
    ui.destroy(*h.renderer.rhi_device());
    h.renderer.wait_idle();
    owner.reset();
    SFT::Async::Scheduler::shutdown();
    if (g_failures == 0) std::cout << "UiSceneViewportGpuTest: ok\n";
    return g_failures == 0 ? 0 : 1;
}
