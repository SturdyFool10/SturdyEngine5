// Measures what every built-in frame feature reads from and publishes to the frame's blackboard, by tracing real frames with as many features
// enabled as possible. Prints the table (the source of Renderer/Graph/EngineFeatures.cpp's contract list) and fails when a feature touches a
// semantic its declared contract does not list. SKIPs (exit 0) without a Vulkan device.

#include <Async/Async.hpp>
#include <Renderer/Graph/EngineFeatures.hpp>
#include <Renderer/RendererModule.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>

#include <glm/gtc/matrix_transform.hpp>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer;

    constexpr u32 kSize = 256;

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

    struct Seen {
        std::set<std::string> texture_reads, texture_writes, buffer_reads, buffer_writes;
    };

} // namespace

int main() {
    namespace fs = std::filesystem;
    fs::current_path(fs::path(__FILE__).parent_path().parent_path().parent_path());
    auto renderer_owner = std::make_unique<SFT::Renderer::Renderer>();
    SFT::Renderer::Renderer &renderer = *renderer_owner;

    SFT::WindowManager::WindowManager window_manager;
    SFT::WindowManager::WindowConfig window_config{};
    window_config.title = "FeatureContractProbeGpuTest";
    window_config.extent = {kSize, kSize};
    window_config.visible = false;
    window_config.graphics_api = SFT::WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<SFT::WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    Core::RenderSurfaceHandle surface{};
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](SFT::WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "FeatureContractProbeGpuTest";
        info.window = &window;
        auto s = renderer.initialize(info);
        if (!s) {
            skip_reason = s.error().message;
            return false;
        }
        surface = *s;
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    auto target = renderer.create_offscreen_render_target(OffscreenRenderTargetDescription{.extent = {kSize, kSize}, .label = "probe target"});
    if (!target) return 1;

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
    material_desc.label = "probe plane";
    auto displaced = renderer.create_displaced_material(material_desc);
    auto mesh = displaced ? renderer.create_displaced_mesh(*displaced, vertices, indices, "probe plane") : Core::RendererExpected<MeshHandle>{std::unexpected(displaced.error())};
    if (!mesh) {
        std::cerr << "FAILED: scene setup\n";
        return 1;
    }

    // Trace every feature.
    std::map<std::string, Seen> seen;
    std::vector<std::string> order;
    renderer.edit_frame_pipeline([&](FramePipeline &pipeline) {
        for (const std::string &name : pipeline.names()) {
            order.push_back(name);
            (void)pipeline.wrap(name, [&seen, name](FrameBuildContext &context, const FrameFeatureFn &inner) -> Core::RendererResult {
                RenderGraphBlackboard::Trace trace;
                // Names of every published texture/buffer before and after, to map the handles the feature's passes touch back to semantics.
                std::map<u32, std::string> texture_names, buffer_names;
                const auto collect = [&] {
                    context.resources.for_each_texture([&](std::string_view key, RenderGraphTextureHandle h) { if (h) texture_names[h.index] = std::string(key); });
                    context.resources.for_each_buffer([&](std::string_view key, RenderGraphBufferHandle h) { if (h) buffer_names[h.index] = std::string(key); });
                };
                collect();
                const usize passes_before = context.graph.declared_pass_count();
                context.resources.set_trace(&trace);
                const Core::RendererResult result = inner(context);
                context.resources.set_trace(nullptr);
                collect();
                for (usize p = passes_before; p < context.graph.declared_pass_count(); ++p) {
                    const RenderGraph::DeclaredPassAccess access = context.graph.declared_pass(p);
                    for (const auto h : access.texture_reads) if (const auto it = texture_names.find(h.index); it != texture_names.end()) trace.texture_reads.push_back(it->second);
                    for (const auto h : access.texture_writes) if (const auto it = texture_names.find(h.index); it != texture_names.end()) trace.texture_writes.push_back(it->second);
                    for (const auto h : access.buffer_reads) if (const auto it = buffer_names.find(h.index); it != buffer_names.end()) trace.buffer_reads.push_back(it->second);
                    for (const auto h : access.buffer_writes) if (const auto it = buffer_names.find(h.index); it != buffer_names.end()) trace.buffer_writes.push_back(it->second);
                }
                Seen &s = seen[name];
                s.texture_reads.insert(trace.texture_reads.begin(), trace.texture_reads.end());
                s.texture_writes.insert(trace.texture_writes.begin(), trace.texture_writes.end());
                s.buffer_reads.insert(trace.buffer_reads.begin(), trace.buffer_reads.end());
                s.buffer_writes.insert(trace.buffer_writes.begin(), trace.buffer_writes.end());
                return result;
            });
        }
    });

    SceneRenderable plane{};
    plane.mesh = *mesh;
    plane.material = displaced->instance;
    plane.stable_id = 1;
    plane.cull_mode = RHI::CullMode::None;
    plane.world_transform = glm::mat4{1.0f};
    // Several settings variants so features that are off by default run.
    const auto run_variant = [&](auto &&configure, int frames) {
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
        configure(desc.view.render_graph.frame);
        static u64 frame_index = 0;
        for (int i = 0; i < frames; ++i) {
            desc.frame.frame_index = frame_index++;
            if (Core::RendererResult r = renderer.render_frame(desc); !r) {
                std::cerr << "render_frame failed: " << r.error().message << '\n';
                return false;
            }
        }
        renderer.wait_idle();
        return true;
    };
    bool ok = run_variant([](SFT::RenderSettings::FrameSettings &) {}, 3);
    ok &= run_variant([](SFT::RenderSettings::FrameSettings &f) {
        f.bloom.enabled = true;
        f.ambient_occlusion.enabled = true;
        f.shadows.enabled = true;
        f.volumetric_fog.enabled = true;
        f.reflections.screen_space = true;
        f.depth_of_field.enabled = true;
        f.motion_blur.enabled = true;
        f.screen_space_gi.enabled = true;
        f.color_grade.enabled = true;
        f.auto_exposure.enabled = true;
        f.camera_emulation.enabled = true;
    }, 3);
    if (!ok) std::cerr << "NOTE: a variant failed to render; the table below may be incomplete\n";

    std::cout << "// feature contracts (reads -> writes), measured\n";
    for (const std::string &name : order) {
        const Seen &s = seen[name];
        const auto join = [](const std::set<std::string> &set) {
            std::string out;
            for (const std::string &k : set) out += (out.empty() ? "" : ", ") + k;
            return out;
        };
        std::cout << name << "\n  tex in : " << join(s.texture_reads) << "\n  tex out: " << join(s.texture_writes) << "\n  buf in : " << join(s.buffer_reads) << "\n  buf out: " << join(s.buffer_writes) << '\n';
    }
    // The declared contracts (Renderer/Graph/EngineFeatures.cpp) must cover everything measured, or an edit of the node graph could break an
    // ordering the feature relies on.
    int undeclared = 0;
    const auto strip = [](const std::string &key) { return key.rfind("sturdy.render.", 0) == 0 ? key.substr(14) : key; };
    const auto covered = [&](const std::set<std::string> &measured, const auto &declared_names, const std::string &feature, const char *what) {
        // The contract lists its names as `UString`s in some places and `std::string`s in others.
        std::vector<std::string> declared;
        for (const auto &declared_name : declared_names) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(declared_name)>, std::string>) {
                declared.push_back(declared_name);
            } else {
                declared.push_back(declared_name.cpp_string());
            }
        }
        for (const std::string &key : measured) {
            if (std::ranges::find(declared, strip(key)) == declared.end()) {
                std::cerr << "UNDECLARED: feature '" << feature << "' " << what << " '" << strip(key) << "'\n";
                ++undeclared;
            }
        }
    };
    for (const std::string &name : order) {
        const Graph::EngineFeatureContract &contract = Graph::engine_feature_contract(name);
        const Seen &s = seen[name];
        covered(s.texture_reads, contract.texture_reads, name, "reads texture");
        covered(s.texture_writes, contract.texture_writes, name, "writes texture");
        covered(s.buffer_reads, contract.buffer_reads, name, "reads buffer");
        covered(s.buffer_writes, contract.buffer_writes, name, "writes buffer");
    }
    std::cout << (undeclared == 0 ? "contracts cover every measured access\n" : "contracts are missing accesses\n");
    std::cout.flush();
    renderer.wait_idle();
    renderer_owner.reset();
    SFT::Async::Scheduler::shutdown();
    return undeclared == 0 && ok ? 0 : 1;
}
