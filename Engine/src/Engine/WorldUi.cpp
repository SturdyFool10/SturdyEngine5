#include <Engine/WorldUi.hpp>

#include <algorithm>

#include <glm/gtc/matrix_inverse.hpp>

#include <Engine/EngineModule.hpp>

namespace SFT::Engine {

    namespace G = SFT::Renderer::Graph;

    namespace {

        /// One panel as it was seen at the last sync.
        struct PanelView {
            Ecs::Entity entity{};
            WorldUiPanel panel{};
            glm::mat4 transform{1.0f};
            UiTree tree{};
            RenderTargetHandle target{};
        };

        [[nodiscard]] UI::UiWorldPlane plane_of(const WorldUiPanel &panel, const glm::mat4 &transform) {
            const glm::vec3 right = glm::vec3{transform * glm::vec4{panel.size.x, 0.0f, 0.0f, 0.0f}};
            const glm::vec3 down = glm::vec3{transform * glm::vec4{0.0f, -panel.size.y, 0.0f, 0.0f}};
            const glm::vec3 top_left = glm::vec3{transform * glm::vec4{-panel.size.x * 0.5f, panel.size.y * 0.5f, 0.0f, 1.0f}};
            return UI::UiWorldPlane{.origin = top_left, .u_axis = right, .v_axis = down};
        }

        [[nodiscard]] std::string texture_name(Ecs::Entity entity) { return "world_ui." + std::to_string(entity.index) + "." + std::to_string(entity.generation); }

    } // namespace

    struct WorldUi::Impl {
        // Graph state: touched only from the thread that calls `sync` (the update thread).
        std::shared_ptr<G::GraphDefinition> definition;
        std::shared_ptr<G::UiLayerSources> sources;
        std::shared_ptr<G::PipelineService> kernels;
        std::shared_ptr<G::GraphFrameHost> host;
        bool installed = false;
        Renderer::Renderer *installed_on = nullptr;
        u64 signature = 0;
        struct PanelNode {
            Ecs::Entity entity{};
            G::NodeId node{};
            G::PropertyBag last{};
        };
        std::vector<PanelNode> panel_nodes;
        std::vector<G::NodeId> owned;

        // Picking state: written by `sync`, read by pointer routing from any thread.
        mutable Async::Mutex<std::vector<PanelView>> views;

        void ensure_installed(Engine &engine) {
            Renderer::Renderer *renderer = engine.renderer();
            if (renderer == nullptr) return;
            if (installed && installed_on == renderer) return;
            auto registry = std::make_shared<G::NodeRegistry>();
            definition = std::make_shared<G::GraphDefinition>(registry);
            sources = std::make_shared<G::UiLayerSources>();
            G::register_ui_nodes(*registry, sources);
            kernels = G::make_compute_kernel_service(*renderer);
            host = std::make_shared<G::GraphFrameHost>(definition, kernels);
            installed = G::install_graph_feature(*renderer, host, "world_ui", "tone_mapping");
            installed_on = renderer;
            signature = 0;
            panel_nodes.clear();
            owned.clear();
        }

        /// Re-creates the nodes for a changed set of panels: scene -> panel 0 -> panel 1 -> ... -> publish.
        void rebuild(Engine &engine, const std::vector<PanelView> &panels) {
            for (const G::NodeId id : owned) (void)definition->remove_node(id);
            owned.clear();
            panel_nodes.clear();
            if (panels.empty()) return;
            auto rec = definition->record();
            const G::NodeRef scene = rec.add_node("frame.texture", "world_ui.scene", G::PropertyBag{{"frame_texture", std::string("scene_color")}});
            const G::NodeRef depth = rec.add_node("frame.texture", "world_ui.depth", G::PropertyBag{{"frame_texture", std::string("scene_depth")}});
            std::vector<G::NodeRef> panel_refs;
            G::NodeRef previous = scene;
            for (usize i = 0; i < panels.size(); ++i) {
                const std::string name = texture_name(panels[i].entity);
                Engine *engine_ptr = &engine;
                const RenderTargetHandle target = panels[i].target;
                host->expose_renderer_texture(name, [engine_ptr, target]() { return engine_ptr->offscreen_render_target_texture(target); });
                const G::NodeRef tex = rec.add_node("frame.texture", "world_ui.tex." + std::to_string(i), G::PropertyBag{{"frame_texture", name}});
                const G::NodeRef panel = rec.add_node("ui.world_panel", "world_ui.panel." + std::to_string(i));
                rec.connect(previous, "out", panel, "scene");
                rec.connect(depth, "out", panel, "depth");
                rec.connect(tex, "out", panel, "ui");
                panel_refs.push_back(panel);
                previous = panel;
            }
            const G::NodeRef publish = rec.add_node("frame.publish", "world_ui.publish", G::PropertyBag{{"frame_texture", std::string("scene_color")}});
            rec.connect(previous, "out", publish, "in");
            const G::CommitResult result = rec.commit();
            for (const G::NodeId id : result.added) {
                if (id) owned.push_back(id);
            }
            // Added order: scene, depth, then (tex, panel) per panel, then publish.
            for (usize i = 0; i < panels.size(); ++i) {
                const usize index = 2 + i * 2 + 1;
                if (index < result.added.size()) panel_nodes.push_back(PanelNode{panels[i].entity, result.added[index], {}});
            }
        }
    };

    WorldUi::WorldUi() : impl_(std::make_unique<Impl>()) {}
    WorldUi::~WorldUi() = default;

    void WorldUi::shutdown() noexcept {
        if (impl_->host) impl_->host->shutdown();
        impl_->host.reset();
        impl_->definition.reset();
        impl_->kernels.reset();
        impl_->installed = false;
        impl_->installed_on = nullptr;
        impl_->panel_nodes.clear();
        impl_->owned.clear();
        auto views = impl_->views.lock();
        views->clear();
    }

    usize WorldUi::panel_count() const {
        auto views = impl_->views.lock();
        return views->size();
    }

    std::shared_ptr<G::GraphDefinition> WorldUi::definition() const { return impl_->definition; }

    void WorldUi::sync(Engine &engine) {
        Impl &s = *impl_;
        // Collect the panels (the query is released before any graph work).
        std::vector<PanelView> panels;
        for (auto [entity, panel, transform, tree] : engine.ecs_world().query<const WorldUiPanel, const WorldTransform, UiTree>()) {
            if (!tree.valid()) continue;
            const auto target = tree.target();
            const auto *offscreen = std::get_if<UiOffscreenTarget>(&target);
            if (offscreen == nullptr || !offscreen->target.is_valid()) continue;
            panels.push_back(PanelView{entity, panel, transform.value, tree, offscreen->target});
        }
        std::ranges::sort(panels, [](const PanelView &a, const PanelView &b) { return a.entity.index != b.entity.index ? a.entity.index < b.entity.index : a.entity.generation < b.entity.generation; });
        {
            auto views = s.views.lock();
            *views = panels;
        }
        if (panels.empty() && !s.installed) return;
        s.ensure_installed(engine);
        if (!s.installed) return;

        // Only visible panels are in the graph; a change in who is there rebuilds the chain.
        std::vector<PanelView> shown;
        for (const PanelView &p : panels) {
            if (p.panel.visible && p.panel.opacity > 0.0f) shown.push_back(p);
        }
        u64 signature = shown.size();
        for (const PanelView &p : shown) signature = G::hash_combine(signature, G::hash_combine(p.entity.index, G::hash_combine(p.entity.generation, p.target.value)));
        if (signature != s.signature) {
            s.rebuild(engine, shown);
            s.signature = signature;
        }
        // Per-frame properties: where each panel is and how it looks.
        for (usize i = 0; i < s.panel_nodes.size() && i < shown.size(); ++i) {
            const PanelView &p = shown[i];
            const UI::UiWorldPlane plane = plane_of(p.panel, p.transform);
            G::PropertyBag config = G::world_panel_config(G::WorldPanelGeometry{.origin = plane.origin, .u = plane.u_axis, .v = plane.v_axis}, p.panel.opacity);
            config.set("brightness", static_cast<f64>(p.panel.brightness));
            config.set("curvature", static_cast<f64>(p.panel.curvature));
            config.set("double_sided", p.panel.double_sided);
            if (!(config == s.panel_nodes[i].last)) {
                (void)s.definition->set_config(s.panel_nodes[i].node, config);
                s.panel_nodes[i].last = std::move(config);
            }
        }
    }

    std::optional<WorldUiHit> WorldUi::pick(glm::vec3 origin, glm::vec3 direction) const {
        std::vector<PanelView> panels;
        {
            auto views = impl_->views.lock();
            panels = *views;
        }
        std::optional<WorldUiHit> best;
        for (const PanelView &p : panels) {
            if (!p.panel.interactive || !p.panel.visible) continue;
            const UI::UiWorldPlane plane = plane_of(p.panel, p.transform);
            const auto uv = UI::ui_uv_at_ray(plane, origin, direction);
            if (!uv) continue;
            const glm::vec3 normal = glm::cross(plane.u_axis, plane.v_axis);
            const f32 distance = glm::dot(normal, plane.origin - origin) / glm::dot(normal, direction);
            if (!best || distance < best->distance) {
                const glm::vec2 extent = p.tree.last_extent();
                best = WorldUiHit{p.entity, UI::ui_pixel_from_uv(*uv, extent), distance};
            }
        }
        return best;
    }

    std::optional<WorldUiHit> WorldUi::point(glm::vec3 origin, glm::vec3 direction, bool down) {
        const std::optional<WorldUiHit> hit = pick(origin, direction);
        std::vector<PanelView> panels;
        {
            auto views = impl_->views.lock();
            panels = *views;
        }
        for (PanelView &p : panels) {
            if (hit && hit->entity == p.entity) {
                const glm::vec2 extent = p.tree.last_extent();
                p.tree.point_at(glm::vec2{hit->pixel.x / std::max(extent.x, 1.0f), hit->pixel.y / std::max(extent.y, 1.0f)}, down);
            } else {
                p.tree.point_at(std::nullopt, false);
            }
        }
        return hit;
    }

    std::optional<WorldUiHit> WorldUi::point_from_screen(const glm::mat4 &view_projection, glm::vec3 camera_position, glm::vec2 screen_pixel, glm::vec2 frame_extent, bool down, bool reversed_z) {
        const UI::UiRay ray = UI::ui_ray_through_pixel(glm::inverse(view_projection), camera_position, screen_pixel, frame_extent, reversed_z);
        return point(ray.origin, ray.direction, down);
    }

} // namespace SFT::Engine
