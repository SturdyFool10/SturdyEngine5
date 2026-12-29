// The engine's whole frame as a node graph on a real device: every built-in feature is a node (`engine.<feature>`), the frame renders through the
// graph with the same result as the flat feature list, and the parts can be replaced, removed, connected and extended: a custom compute node is
// spliced between lighting and everything that reads the scene colour (the engine's own bloom, tone mapping, ... then read *its* texture through
// ordinary pin connections), a built-in feature is replaced by a node of our own, and removing the custom node restores the original frame.
// SKIPs (exit 0) without a Vulkan device.

#include <Async/Async.hpp>
#include <Renderer/Graph/EngineFeatures.hpp>
#include <Renderer/Graph/KernelPipelines.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>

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
    };

    struct Harness {
        SFT::Renderer::Renderer renderer;
        Core::RenderSurfaceHandle surface{};
        OffscreenRenderTargetHandle target{};
        u64 frame = 0;
        MeshHandle mesh{};
        MaterialInstanceHandle material{};
    };

    bool read_back(Harness &h, Image &image) {
        RHI::RhiDevice *device = h.renderer.rhi_device();
        const TextureResource *resource = h.renderer.texture(h.renderer.offscreen_render_target_texture(h.target));
        if (device == nullptr || resource == nullptr) return false;
        const u64 row_pitch = ((static_cast<u64>(kSize) * 4u + 255u) / 256u) * 256u;
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = row_pitch * kSize, .usage = RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::HostReadback, .label = "engine graph readback"});
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "engine graph readback"});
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
        auto fence = device->create_fence(RHI::FenceDesc{.label = "engine graph readback fence"});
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

    bool render(Harness &h, Image &image) {
        SceneRenderable plane{};
        plane.mesh = h.mesh;
        plane.material = h.material;
        plane.stable_id = 1;
        plane.cull_mode = RHI::CullMode::None;
        RenderFrameDesc desc{};
        desc.surface = h.surface;
        desc.offscreen_target = h.target;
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
        desc.view.render_graph.frame.bloom.enabled = false;
        desc.view.render_graph.frame.shadows.contact_shadows = false;
        for (int i = 0; i < 2; ++i) {
            desc.frame.frame_index = h.frame++;
            if (Core::RendererResult r = h.renderer.render_frame(desc); !r) {
                std::cerr << "render_frame failed: " << r.error().message << '\n';
                return false;
            }
        }
        h.renderer.wait_idle();
        return read_back(h, image);
    }

    f64 mean_luma(const Image &a) {
        f64 sum = 0.0;
        for (const u8 v : a.rgb) sum += v;
        return sum / static_cast<f64>(a.rgb.size());
    }
    f64 mean_diff(const Image &a, const Image &b) {
        f64 sum = 0.0;
        for (usize i = 0; i < a.rgb.size(); ++i) sum += std::abs(int(a.rgb[i]) - int(b.rgb[i]));
        return sum / static_cast<f64>(a.rgb.size());
    }

    // ---- a custom node that scales the scene colour, written only against the public node API ----
    const std::string kScaleSource =
        "Texture2D<float4> src;\n[format(\"rgba16f\")] WTexture2D<float4> dst;\n"
        "[shader(\"compute\")][numthreads(8, 8, 1)]\n"
        "void scaleMain(uint3 id : SV_DispatchThreadID) {\n"
        "    uint w; uint h; src.GetDimensions(w, h);\n"
        "    if (id.x >= w || id.y >= h) return;\n"
        "    float4 c = src.Load(int3(id.xy, 0));\n"
        "    dst.Store(int2(id.xy), float4(c.rgb * 0.2, c.a));\n"
        "}\n";

    G::PipelineRequest scale_request() {
        return G::make_compute_kernel_request("test_scale", G::ComputeKernelPayload{.shader_path = "Shaders/engine_graph_test_scale.slang", .module_name = "engine_graph_test_scale",
                                                                                     .entry_point = "scaleMain", .source = kScaleSource, .label = "engine graph test scale"});
    }

    std::shared_ptr<G::FunctionNodeType> make_scale_node() {
        return std::make_shared<G::FunctionNodeType>(
            "fx.scale_scene",
            [](G::NodeDecl &decl, const G::PropertyBag &) {
                decl.kind = G::NodeKind::Compute;
                decl.missing_shader = G::MissingShaderPolicy::Skip; // until the kernel is ready the frame simply goes on without this effect
                G::add_sequence_pins(decl);
                G::PinDecl in;
                in.name = "in";
                in.direction = G::PinDirection::Input;
                in.access = G::AccessKind::SampledRead;
                in.semantic = "sturdy.render.scene-hdr-color";
                decl.pins.push_back(std::move(in));
                G::PinDecl out;
                out.name = "out";
                out.direction = G::PinDirection::Output;
                out.access = G::AccessKind::StorageWrite;
                out.semantic = "sturdy.render.scene-hdr-color";
                out.resource = G::ResourceDesc::texture_2d(RHI::Format::RGBA16Float, 1, 1,
                                                           RHI::TextureUsage::Storage | RHI::TextureUsage::Sampled | RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::TransferSrc | RHI::TextureUsage::TransferDst);
                out.resource.texture.size_source = "frame.render";
                decl.pins.push_back(std::move(out));
                G::PipelineRequirement requirement;
                requirement.key = scale_request().identity.key();
                requirement.logical_name = "test_scale";
                decl.pipelines.push_back(std::move(requirement));
            },
            [](G::ExecuteContext &ctx) -> G::NodeResult {
                auto &lc = *ctx.backend_as<G::LoweringContext>();
                const ComputeKernelId *kernel =G::compute_kernel_of(ctx.service->get(ctx.pipelines.front()));
                if (kernel == nullptr) return std::unexpected(G::NodeError{G::NodeError::Code::ShaderUnavailable, "the scale kernel is not ready"});
                const RenderGraphTextureHandle in = lc.texture(ctx, "in"), out = lc.texture(ctx, "out");
                if (!in || !out) return std::unexpected(G::NodeError{G::NodeError::Code::InvalidInput, "the node needs its scene color input and output"});
                const Core::Extent2D extent = lc.frame->module.render_extent;
                SFT::Renderer::Renderer *renderer = &lc.frame->renderer;
                const ComputeKernelId kernel_id = *kernel;
                const UString label = G::LoweringContext::label(ctx);
                lc.graph.add_compute_pass(label)
                    .add_sampled_texture(in)
                    .add_storage_texture(RenderGraphStorageTextureAccessDesc{.texture = out, .read = false, .write = true})
                    .set_execute([renderer, &lc, kernel_id, in, out, extent](RenderGraphComputeContext &cc) -> Core::RendererResult {
                        std::vector<RHI::BindGroupHandle> groups;
                        const ComputeBinding bindings[] = {{"src", cc.texture(in).default_view}, {"dst", cc.texture(out).default_view}};
                        const Core::RendererResult r = renderer->record_compute_kernel(cc.compute_pass(), kernel_id, bindings, {}, glm::uvec3{(extent.x + 7u) / 8u, (extent.y + 7u) / 8u, 1u}, groups);
                        lc.adopt(std::move(groups));
                        return r;
                    });
                return {};
            },
            [](G::PrepareContext &ctx, const G::PropertyBag &) -> G::NodeResult {
                if (ctx.pipelines != nullptr) (void)ctx.pipelines->request(scale_request());
                return {};
            });
    }

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    auto owner = std::make_unique<Harness>();
    Harness &h = *owner;

    SFT::WindowManager::WindowManager window_manager;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "EngineFrameGraphGpuTest";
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
        info.app_name = "EngineFrameGraphGpuTest";
        info.window = &window;
        auto s = h.renderer.initialize(info);
        if (!s) {
            skip_reason = s.error().message;
            return false;
        }
        h.surface = *s;
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    auto target = h.renderer.create_offscreen_render_target(OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "engine graph target"});
    if (!target) return 1;
    h.target = *target;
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
    material_desc.base_color = {0.8f, 0.7f, 0.6f, 1.0f};
    material_desc.label = "engine graph plane";
    auto displaced = h.renderer.create_displaced_material(material_desc);
    auto mesh = displaced ? h.renderer.create_displaced_mesh(*displaced, vertices, indices, "engine graph plane") : Core::RendererExpected<MeshHandle>{std::unexpected(displaced.error())};
    if (!mesh) return 1;
    h.mesh = *mesh;
    h.material = displaced->instance;

    // ---- the flat feature list renders the frame ----
    Image baseline;
    if (!check(render(h, baseline), "the flat pipeline renders")) return 1;
    check(mean_luma(baseline) > 5.0, "the baseline image is not black");

    // ---- the same frame through the node graph ----
    G::EngineFrameGraph frame_graph(h.renderer);
    frame_graph.install();
    const usize scene_nodes = frame_graph.scene()->node_count(), post_nodes = frame_graph.post()->node_count();
    std::cout << "engine nodes: scene " << scene_nodes << ", post " << post_nodes << '\n';
    check(scene_nodes >= 18 && post_nodes >= 12, "every built-in feature is a node (scene and post stages)");
    for (const char *feature : {"gbuffer", "lighting", "shadow_maps", "hiz_build", "bloom", "tone_mapping", "overlay_passes", "color_grade", "reflections", "volumetric_fog"}) {
        check(frame_graph.node(feature).has_value(), std::string("the feature '") + feature + "' is a node");
    }
    // Connections follow the data: lighting reads what the G-buffer wrote; tone mapping reads the scene colour the last colour effect wrote.
    {
        const auto gbuffer = *frame_graph.node("gbuffer");
        const auto lighting = *frame_graph.node("lighting");
        bool gbuffer_feeds_lighting = false;
        for (const G::EdgeInfo &e : frame_graph.scene()->edges_of(lighting)) gbuffer_feeds_lighting |= e.from == gbuffer && e.to == lighting && e.from_pin == "gbuffer-albedo";
        check(gbuffer_feeds_lighting, "the G-buffer node feeds the lighting node through the albedo pin");
    }

    Image through_graph;
    check(render(h, through_graph), "the frame renders through the node graph");
    const f64 same = mean_diff(through_graph, baseline);
    std::cout << "through the graph vs the flat list: mean diff " << same << '\n';
    check(same < 1.0, "the graph produces the same frame as the flat feature list");
    {
        const auto snapshot = frame_graph.host(FrameStage::Scene)->last_snapshot();
        check(snapshot && !snapshot->has_errors() && snapshot->stats().scheduled >= 18, "the scene stage compiled into a clean plan");
        const auto *gb = snapshot ? snapshot->find("engine.gbuffer") : nullptr;
        const auto *li = snapshot ? snapshot->find("engine.lighting") : nullptr;
        check(gb && li && gb->order < li->order, "the plan keeps the pipeline's order (G-buffer before lighting)");
        const G::RunReport report = frame_graph.host(FrameStage::Scene)->last_report();
        check(report.failed == 0 && !report.execution_failed, "no engine node failed");
        const auto post = frame_graph.host(FrameStage::Post)->last_snapshot();
        check(post && !post->has_errors() && post->find("engine.tone_mapping") != nullptr, "the post stage compiled into a clean plan with tone mapping");
    }

    // ---- connect a node of our own into the frame: scale the scene colour between lighting and everything after it ----
    frame_graph.registry()->register_type(make_scale_node());
    const auto lighting = *frame_graph.node("lighting");
    auto scale = frame_graph.insert_after(lighting, FrameStage::Scene, "fx.scale_scene", "fx.scale");
    check(scale.has_value(), "a custom node is placed into the engine's frame after lighting");
    if (!scale) return 1;
    const usize moved = G::splice_after(*frame_graph.scene(), lighting, "scene-hdr-color", *scale, "in", "out");
    check(moved >= 1, "the consumers of lighting's scene colour now read the custom node's output");
    // The kernel compiles in the background; until it is ready the frame goes on without the effect.
    Image during;
    check(render(h, during), "a frame renders while the custom node's kernel is compiling");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    Image scaled;
    bool darker = false;
    while (std::chrono::steady_clock::now() < deadline) {
        if (!render(h, scaled)) break;
        if (mean_luma(scaled) < 0.75 * mean_luma(baseline)) {
            darker = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(darker, "the engine's own passes after the custom node (tone mapping, ...) used its texture: the image got darker (" + std::to_string(mean_luma(scaled)) + " vs " + std::to_string(mean_luma(baseline)) + ")");

    // ---- take the custom node out again: what fed it feeds its consumers; the frame is the original frame ----
    check(frame_graph.remove(*scale, FrameStage::Scene), "the custom node is removed");
    Image restored;
    check(render(h, restored), "the frame renders after the removal");
    check(mean_diff(restored, baseline) < 1.0, "removing the node restores the original frame (diff " + std::to_string(mean_diff(restored, baseline)) + ")");

    // ---- replace a built-in feature with a node of our own ----
    auto builtin_calls = std::make_shared<std::atomic<int>>(0);
    h.renderer.edit_frame_pipeline([&](FramePipeline &pipeline) {
        (void)pipeline.wrap("color_grade", [builtin_calls](FrameBuildContext &context, const FrameFeatureFn &inner) {
            ++*builtin_calls;
            return inner(context);
        });
    });
    (void)render(h, restored);
    check(*builtin_calls > 0, "the built-in colour grade feature runs as a node");
    const int before = *builtin_calls;
    auto custom_ran = std::make_shared<std::atomic<int>>(0);
    const G::EngineFeatureContract &contract = G::engine_feature_contract("color_grade");
    check(frame_graph.replace_feature("color_grade", std::make_shared<G::FunctionNodeType>(
                                                         "engine.color_grade",
                                                         [contract](G::NodeDecl &decl, const G::PropertyBag &) {
                                                             decl.kind = G::NodeKind::Cpu;
                                                             decl.side_effect = true;
                                                             G::add_sequence_pins(decl);
                                                             for (const auto &contract_name : contract.texture_reads) {
                                                                 const std::string name = contract_name.cpp_string();
                                                                 G::PinDecl pin;
                                                                 pin.name = name;
                                                                 pin.direction = G::PinDirection::Input;
                                                                 pin.optional = true;
                                                                 pin.semantic = "sturdy.render." + name;
                                                                 decl.pins.push_back(std::move(pin));
                                                             }
                                                             for (const auto &contract_name : contract.texture_writes) {
                                                                 const std::string name = contract_name.cpp_string();
                                                                 G::PinDecl pin;
                                                                 pin.name = name;
                                                                 pin.direction = G::PinDirection::Output;
                                                                 pin.semantic = "sturdy.render." + name;
                                                                 pin.resource = G::ResourceDesc::texture_2d(RHI::Format::Undefined, 1, 1, RHI::TextureUsage::None);
                                                                 pin.resource.lifetime = G::Lifetime::External;
                                                                 pin.resource.alias = G::AliasPolicy::Forbidden;
                                                                 pin.resource.late_bound = true;
                                                                 decl.pins.push_back(std::move(pin));
                                                             }
                                                         },
                                                         [custom_ran](G::ExecuteContext &) -> G::NodeResult {
                                                             ++*custom_ran;
                                                             return {};
                                                         })),
          "the colour grade node is replaced by a custom node");
    Image replaced;
    check(render(h, replaced), "the frame renders with the replaced node");
    check(*custom_ran > 0 && *builtin_calls == before, "the replacement runs and the built-in feature no longer does");
    check(mean_diff(replaced, baseline) < 1.5, "a replacement that leaves the colour alone keeps the frame (diff " + std::to_string(mean_diff(replaced, baseline)) + ")");

    // ---- a feature added to the pipeline after the graph was built becomes a node in its place ----
    auto late_calls = std::make_shared<std::atomic<int>>(0);
    h.renderer.edit_frame_pipeline([&](FramePipeline &pipeline) {
        (void)pipeline.insert_before("tone_mapping", "late_feature", [late_calls](FrameBuildContext &) -> Core::RendererResult {
            ++*late_calls;
            return {};
        });
    });
    check(!frame_graph.node("late_feature").has_value(), "the new feature has no node yet");
    frame_graph.sync_features();
    const auto late = frame_graph.node("late_feature");
    check(late.has_value(), "syncing adds a node for the new feature");
    Image with_late;
    check(render(h, with_late), "the frame renders with the late feature");
    check(*late_calls > 0, "the late feature runs as a node");
    check(mean_diff(with_late, baseline) < 1.5, "a feature that draws nothing leaves the frame as it was");
    {
        const auto snapshot = frame_graph.host(FrameStage::Post)->last_snapshot();
        const auto *l = snapshot ? snapshot->find("engine.late_feature") : nullptr;
        const auto *t = snapshot ? snapshot->find("engine.tone_mapping") : nullptr;
        check(l && t && l->order < t->order, "the new node runs before tone mapping, where the pipeline put it");
    }
    check(frame_graph.remove_feature("late_feature") && !frame_graph.node("late_feature").has_value(), "a feature's node can be removed");
    frame_graph.sync_features();
    check(!frame_graph.node("late_feature").has_value(), "a removed feature stays out when features are synced");

    // ---- back to the flat list ----
    frame_graph.uninstall();
    Image flat_again;
    check(render(h, flat_again), "the flat pipeline renders again after uninstalling");
    check(mean_diff(flat_again, baseline) < 1.5, "uninstalling returns the original frame");

    frame_graph.shutdown();
    h.renderer.wait_idle();
    owner.reset();
    SFT::Async::Scheduler::shutdown();
    if (g_failures == 0) std::cout << "EngineFrameGraphGpuTest: ok\n";
    return g_failures == 0 ? 0 : 1;
}
