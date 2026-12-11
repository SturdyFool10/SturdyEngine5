// The UI layer on the node render graph, in 3D, inside a real frame (plans/render-graph-v2.md, UI integration):
//   * the node graph runs inside the engine's frame (GraphFrameHost installed as a frame feature);
//   * `ui.layer` draws a UiSurface into a graph texture;
//   * `ui.world_panel` places that texture in the 3D scene, compiled through the async pipeline service, depth-tested against the scene so a wall
//     in front hides part of it, and `frame.publish` makes the result the frame's scene color (so tone mapping sees it);
//   * the scene keeps rendering while the kernel compiles; the panel appears once it is ready;
//   * editing the node's configuration changes the next frame; a camera ray gives the pointer position on the panel.
// SKIPs (exit 0) without a Vulkan device.

#include <Async/Async.hpp>
#include <Renderer/Graph/FeatureNodes.hpp>
#include <Renderer/Graph/KernelPipelines.hpp>
#include <Renderer/Graph/UiNodes.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/UI/UI.hpp>
#include <Renderer/UI/UiWorld.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;
    namespace G = SFT::Renderer::Graph;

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
        [[nodiscard]] bool red(u32 x, u32 y) const {
            const u8 *p = at(x, y);
            return p[0] > 180 && p[1] < 80 && p[2] < 80;
        }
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
        const TextureHandle sampled = h.renderer.offscreen_render_target_texture(h.target);
        const TextureResource *resource = h.renderer.texture(sampled);
        if (device == nullptr || resource == nullptr) return false;
        const u64 row_pitch = ((static_cast<u64>(kSize) * 4u + 255u) / 256u) * 256u;
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = row_pitch * kSize, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "ui graph readback"});
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "ui graph readback"});
        if (!buffer || !encoder) return false;
        RHI::TextureBarrier to_transfer{.texture = resource->texture,
                                        .src_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader,
                                        .src_access = RHI::AccessFlags::ShaderRead,
                                        .dst_stage = RHI::PipelineStage::Transfer,
                                        .dst_access = RHI::AccessFlags::TransferRead,
                                        .old_layout = RHI::TextureLayout::ShaderReadOnly,
                                        .new_layout = RHI::TextureLayout::TransferSrc};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_transfer, 1});
        (*encoder)->copy_texture_to_buffer(resource->texture, *buffer,
                                           RHI::BufferTextureCopy{.buffer_offset = 0, .buffer_row_length = static_cast<u32>(row_pitch / 4u), .buffer_image_height = kSize, .mip_level = 0,
                                                                  .base_array_layer = 0, .array_layer_count = 1, .texture_offset = {0, 0, 0}, .texture_extent = {kSize, kSize, 1}});
        RHI::TextureBarrier back{.texture = resource->texture,
                                 .src_stage = RHI::PipelineStage::Transfer,
                                 .src_access = RHI::AccessFlags::TransferRead,
                                 .dst_stage = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader,
                                 .dst_access = RHI::AccessFlags::ShaderRead,
                                 .old_layout = RHI::TextureLayout::TransferSrc,
                                 .new_layout = RHI::TextureLayout::ShaderReadOnly};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&back, 1});
        auto command_buffer = (*encoder)->finish();
        auto fence = device->create_fence(RHI::FenceDesc{.label = "ui graph readback fence"});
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

    const glm::vec3 kEye{0.0f, 0.0f, 4.0f};

    glm::mat4 view_matrix() { return glm::lookAt(kEye, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0, 1, 0}); }
    glm::mat4 projection_matrix() { return glm::perspectiveRH_ZO(glm::radians(50.0f), 1.0f, 0.05f, 50.0f); }

    /// One frame of the lit scene (a wall on the right half of the view) with the node graph feature installed.
    bool render(Harness &h, MeshHandle mesh, MaterialInstanceHandle material, Image *image) {
        SceneRenderable wall{};
        wall.mesh = mesh;
        wall.material = material;
        wall.stable_id = 1;
        wall.cull_mode = RHI::CullMode::None;
        wall.casts_shadows = false;
        wall.world_transform = glm::translate(glm::mat4{1.0f}, glm::vec3{1.2f, 0.0f, 0.0f}) * glm::rotate(glm::mat4{1.0f}, glm::radians(90.0f), glm::vec3{1, 0, 0});

        RenderFrameDesc desc{};
        desc.surface = h.surface;
        desc.offscreen_target = h.target;
        desc.frame.framebuffer_width = kSize;
        desc.frame.framebuffer_height = kSize;
        desc.view.camera.world_position = kEye;
        desc.view.camera.view = view_matrix();
        desc.view.camera.projection = projection_matrix();
        desc.view.camera.previous_view_projection = desc.view.camera.projection * desc.view.camera.view;
        desc.view.lighting.sun.direction = glm::normalize(glm::vec3{-0.3f, -0.3f, -1.0f});
        desc.view.lighting.sun.radiance = {3.0f, 2.9f, 2.7f};
        desc.view.renderables = std::span<const SceneRenderable>{&wall, 1};
        desc.view.render_graph.frame.execution_mode = SFT::RenderSettings::ExecutionMode::WaitForCompletion;
        desc.view.render_graph.frame.bloom.enabled = false;
        desc.view.render_graph.frame.shadows.enabled = false;
        for (int i = 0; i < 2; ++i) {
            desc.frame.frame_index = h.frame++;
            if (Core::RendererResult r = h.renderer.render_frame(desc); !r) {
                std::cerr << "render_frame failed: " << r.error().message << '\n';
                return false;
            }
        }
        h.renderer.wait_idle();
        return image == nullptr || read_back(h, *image);
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    auto owner = std::make_unique<Harness>();
    Harness &h = *owner;

    SFT::WindowManager::WindowManager window_manager;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "GraphUiGpuTest";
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
        info.app_name = "GraphUiGpuTest";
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
    auto target = h.renderer.create_offscreen_render_target(OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "ui graph target"});
    if (!target) {
        std::cerr << "FAILED: off-screen target: " << target.error().message << '\n';
        return 1;
    }
    h.target = *target;

    // ---- a wall ----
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
    material_desc.label = "wall";
    auto displaced = h.renderer.create_displaced_material(material_desc);
    if (!displaced) {
        std::cerr << "FAILED: create_displaced_material: " << displaced.error().message << '\n';
        return 1;
    }
    auto mesh = h.renderer.create_displaced_mesh(*displaced, vertices, indices, "wall");
    if (!mesh) {
        std::cerr << "FAILED: create_displaced_mesh: " << mesh.error().message << '\n';
        return 1;
    }

    // ---- the UI that goes on the panel: solid red ----
    UI::UiSurface ui;
    if (!ui.ensure_ready(*h.renderer.rhi_device(), RHI::Format::RGBA16Float)) {
        std::cerr << "FAILED: UI surface could not be created\n";
        return 1;
    }
    const auto build_ui = [&]() {
        UI::Context &ctx = ui.begin_frame({static_cast<f32>(kSize), static_cast<f32>(kSize)}, 1.0f / 60.0f);
        auto root = ctx.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(static_cast<f32>(kSize)), UI::SizingAxis::fixed(static_cast<f32>(kSize))},
                                                .background_color = UI::Color{1.0, 0.0, 0.0, 1.0}});
        (void)root;
    };

    // ---- the node graph, installed in the frame ----
    auto registry = std::make_shared<G::NodeRegistry>();
    auto definition = std::make_shared<G::GraphDefinition>(registry);
    auto sources = std::make_shared<G::UiLayerSources>();
    G::register_ui_nodes(*registry, sources);
    auto kernels = G::make_compute_kernel_service(h.renderer);
    auto host = std::make_shared<G::GraphFrameHost>(definition, kernels);
    check(G::install_graph_feature(h.renderer, host, "node_graph", "tone_mapping"), "the node graph installs into the frame pipeline");
    // The layer's source builds its UI once per frame and hands back the finished overlay.
    sources->set("hud", [&](FrameBuildContext &, Core::Extent2D) {
        build_ui();
        return std::vector<OverlayPass>{ui.finish_overlay(&h.renderer)};
    });

    // Several systems contribute: the UI system adds its layer, the "world" system adds the panel that shows it.
    G::NodeId panel_node{};
    {
        auto ui_system = definition->record();
        auto layer = ui_system.add_node("ui.layer", "hud.layer", G::PropertyBag{{"source", std::string("hud")}, {"width", i64{kSize}}, {"height", i64{kSize}}});
        auto world_system = definition->record();
        auto scene = world_system.add_node("frame.texture", "scene", G::PropertyBag{{"frame_texture", std::string("scene_color")}});
        auto depth = world_system.add_node("frame.texture", "depth", G::PropertyBag{{"frame_texture", std::string("scene_depth")}});
        G::PropertyBag panel_config = G::world_panel_config(G::WorldPanelGeometry{.origin = {-2.0f, 1.0f, -1.0f}, .u = {4.0f, 0.0f, 0.0f}, .v = {0.0f, -2.0f, 0.0f}});
        auto panel = world_system.add_node("ui.world_panel", "hud.panel", panel_config);
        auto out = world_system.add_node("frame.publish", "hud.out", G::PropertyBag{{"frame_texture", std::string("scene_color")}});
        world_system.connect(scene, "out", panel, "scene");
        world_system.connect(depth, "out", panel, "depth");
        const G::CommitResult ui_result = ui_system.commit();
        check(ui_result.errors.empty(), "the UI system's nodes apply");
        // The panel reads the layer: connect across the two recorders' results.
        const G::CommitResult world_result = world_system.commit();
        check(world_result.errors.empty(), "the world system's nodes apply");
        panel_node = world_result.added[2];
        auto link = definition->record();
        link.connect(ui_result.added[0], "out", panel_node, "ui");
        link.connect(panel_node, "out", world_result.added[3], "in");
        check(link.commit().errors.empty(), "the nodes connect across systems");
        (void)out;
    }

    // Existing frame features run as graph nodes, ordered by their connection.
    auto features = std::make_shared<G::FeatureNodeSources>();
    G::register_feature_nodes(*registry, features);
    std::vector<std::string> feature_log;
    features->set("one", [&](FrameBuildContext &) -> Core::RendererResult { feature_log.push_back("one"); return {}; });
    features->set("two", [&](FrameBuildContext &) -> Core::RendererResult { feature_log.push_back("two"); return {}; });
    {
        auto rec = definition->record();
        const G::NodeRef second = rec.add_node("feature.run", "feature.two", G::PropertyBag{{"feature", std::string("two")}});
        const G::NodeRef first = rec.add_node("feature.run", "feature.one", G::PropertyBag{{"feature", std::string("one")}});
        rec.connect(first, "out", second, "after");
        check(rec.commit().errors.empty(), "frame features become nodes");
    }

    // ---- frames while the kernel compiles: the scene must keep rendering ----
    Image image;
    const auto first_start = std::chrono::steady_clock::now();
    check(render(h, *mesh, displaced->instance, &image), "a frame renders while the world panel kernel is still compiling (or just finished)");
    const auto first_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - first_start).count();
    std::cout << "first frame (2 renders + readback): " << first_ms << " ms; kernel state before wait: " << static_cast<int>(kernels->stats().running) << " running\n";
    const bool wall_visible_early = !image.red(200, 128);
    check(wall_visible_early, "the wall is rendered in the first frames: " + image.describe(200, 128));

    // Wait for the pipeline to be ready (it was requested by the node's prepare on the first frame).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (kernels->stats().created < 1 && kernels->stats().failed == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    check(kernels->stats().failed == 0, "the world panel kernel compiles");
    check(kernels->stats().created >= 1, "the world panel kernel is ready");

    check(render(h, *mesh, displaced->instance, &image), "a frame renders with the panel");
    // Panel region left of the wall: red. Where the wall hides the panel: not red. Outside the panel: not red.
    check(image.red(40, 128), "the panel shows the UI where nothing is in front of it: " + image.describe(40, 128));
    check(!image.red(200, 128), "the wall in front of the panel hides it: " + image.describe(200, 128));
    check(!image.red(40, 10), "nothing is drawn outside the panel: " + image.describe(40, 10));
    check(!image.red(128, 245), "nothing is drawn below the panel: " + image.describe(128, 245));
    const auto report = host->last_report();
    check(report.ran >= 3 && report.failed == 0, "the graph's nodes ran in the frame");
    check(host->last_snapshot() && host->last_snapshot()->stats().scheduled >= 4, "the plan holds the layer, panel, publish and frame inputs");

    // ---- the same panel bent around a cylinder (a wrap-around display): its silhouette changes, its middle stays ----
    const auto red_mask = [](const Image &img) {
        std::vector<bool> mask(static_cast<usize>(kSize) * kSize);
        for (u32 y = 0; y < kSize; ++y) {
            for (u32 x = 0; x < kSize; ++x) mask[static_cast<usize>(y) * kSize + x] = img.red(x, y);
        }
        return mask;
    };
    const std::vector<bool> flat_mask = red_mask(image);
    (void)definition->set_property(panel_node, "curvature", 1.4);
    Image curved;
    check(render(h, *mesh, displaced->instance, &curved), "a frame renders with a curved panel");
    // Curved panels need their own kernel build? No: the same kernel; it is ready already.
    const std::vector<bool> curved_mask = red_mask(curved);
    usize flat_count = 0, curved_count = 0, differing = 0;
    for (usize i = 0; i < flat_mask.size(); ++i) {
        flat_count += flat_mask[i] ? 1 : 0;
        curved_count += curved_mask[i] ? 1 : 0;
        differing += flat_mask[i] != curved_mask[i] ? 1 : 0;
    }
    std::cout << "panel pixels: flat " << flat_count << ", curved " << curved_count << ", differing " << differing << '\n';
    check(curved.red(100, 128) && curved_count > 500, "the curved panel is drawn: " + curved.describe(100, 128));
    check(differing > 400, "bending the panel changes its silhouette");
    (void)definition->set_property(panel_node, "curvature", 0.0);

    // ---- live edit: opacity 0 removes the panel on the next frame ----
    (void)definition->set_property(panel_node, "opacity", 0.0);
    check(render(h, *mesh, displaced->instance, &image), "a frame renders after the edit");
    check(!image.red(40, 128), "setting the panel's opacity to 0 hides it on the next frame: " + image.describe(40, 128));
    (void)definition->set_property(panel_node, "opacity", 1.0);

    // ---- removing the node from anywhere takes the panel out ----
    {
        auto remove = definition->record();
        remove.remove_node(panel_node);
        (void)remove.commit();
    }
    check(render(h, *mesh, displaced->instance, &image), "a frame renders after the panel was removed");
    check(!image.red(40, 128), "removing the node removes the panel: " + image.describe(40, 128));

    check(feature_log.size() >= 4 && feature_log[0] == "one" && feature_log[1] == "two" && feature_log.size() % 2 == 0, "feature nodes ran every frame, in their connection order");

    // ---- the pointer: a camera ray through a screen pixel lands on the panel's UI pixel ----
    const UI::UiWorldPlane plane{.origin = {-2.0f, 1.0f, -1.0f}, .u_axis = {4.0f, 0.0f, 0.0f}, .v_axis = {0.0f, -2.0f, 0.0f}};
    const glm::mat4 inverse_vp = glm::inverse(projection_matrix() * view_matrix());
    const auto hit = UI::ui_pixel_at_screen(plane, inverse_vp, kEye, glm::vec2{40.0f, 128.0f}, glm::vec2{static_cast<f32>(kSize)}, glm::vec2{static_cast<f32>(kSize)});
    check(hit.has_value() && std::abs(hit->x - 25.9f) < 2.0f && std::abs(hit->y - 128.0f) < 3.0f, "a camera ray through the left of the screen lands on the panel's pixel (~26,128)");
    check(!UI::ui_pixel_at_screen(plane, inverse_vp, kEye, glm::vec2{40.0f, 10.0f}, glm::vec2{static_cast<f32>(kSize)}, glm::vec2{static_cast<f32>(kSize)}).has_value(), "a ray above the panel misses");

    kernels->wait_idle();
    ui.destroy(*h.renderer.rhi_device());
    h.renderer.wait_idle();
    host->shutdown();
    owner.reset();
    SFT::Async::Scheduler::shutdown();
    if (g_failures == 0) std::cout << "GraphUiGpuTest: ok\n";
    return g_failures == 0 ? 0 : 1;
}
