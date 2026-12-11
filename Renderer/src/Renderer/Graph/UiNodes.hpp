#pragma once

// What the UI layer needs from the node render graph and from 3D (plans/render-graph-v2.md, UI integration).
//
//  * `ui.layer`: a UI (any `UiSurface` overlays) drawn into a graph texture of any size or format, as an ordinary node. Other nodes read the
//    texture: a world-space panel, a blur, a mirror, an export for the application.
//  * `ui.world_panel`: that texture placed in the 3D scene as a flat panel (any position, orientation and size), depth-tested against the scene so
//    walls and props hide it, composited over the frame's scene color by a compute kernel compiled through the async pipeline service. Until the
//    kernel is ready the scene renders without the panel and nothing stalls.
//  * pointer interaction for such a panel is `UI::ui_pixel_at_screen` (camera ray -> panel -> UI pixel), the same input path as an on-screen UI.
//
// ```cpp
// auto sources = std::make_shared<UiLayerSources>();
// register_ui_nodes(*definition->registry(), sources);
// sources->set("monitor", [&](FrameBuildContext &f, Core::Extent2D extent) { return std::vector{ui_surface.make_overlay(snapshot, &renderer)}; });
// auto rec = definition->record();
// auto scene = rec.add_node("frame.texture", "scene", {{"frame_texture", "scene_color"}});
// auto depth = rec.add_node("frame.texture", "depth", {{"frame_texture", "scene_depth"}});
// auto layer = rec.add_node("ui.layer", "monitor.ui", {{"source", "monitor"}, {"width", 512}, {"height", 256}});
// auto panel = rec.add_node("ui.world_panel", "monitor.panel", {{"origin", std::vector<f64>{-1, 1, -2}}, {"u", std::vector<f64>{2, 0, 0}}, {"v", std::vector<f64>{0, -1, 0}}});
// auto out   = rec.add_node("frame.publish", "monitor.out", {{"frame_texture", "scene_color"}});
// rec.connect(scene, "out", panel, "scene"); rec.connect(depth, "out", panel, "depth"); rec.connect(layer, "out", panel, "ui"); rec.connect(panel, "out", out, "in");
// rec.commit();
// ```

#include <Renderer/Graph/FrameHost.hpp>
#include <Renderer/Overlay.hpp>

namespace SFT::Renderer::Graph {

    /// Produces the overlays of one UI layer for a frame; `extent` is the size of the layer's target.
    using UiOverlayProvider = std::function<std::vector<OverlayPass>(FrameBuildContext &, Core::Extent2D extent)>;

    /// Names UI layers so `ui.layer` nodes (which are configuration only, and serialize) can find their content.
    class UiLayerSources {
      public:
        void set(std::string name, UiOverlayProvider provider);
        void remove(const std::string &name);
        [[nodiscard]] UiOverlayProvider find(const std::string &name) const;

      private:
        mutable Async::Mutex<std::map<std::string, UiOverlayProvider>> providers_;
    };

    /// Registers `ui.layer` and `ui.world_panel`.
    ///
    /// `ui.layer` config: `source` (name in `sources`), `width`/`height` in pixels, or `size_source` (a named size, default "frame.presentation"
    /// when width/height are 0), `format` ("rgba16f" default, or "rgba8"). Output `out`.
    ///
    /// `ui.world_panel` inputs `scene` (the frame's scene color), `depth` (scene depth), `ui` (a UI texture); output `out` (scene with the panel).
    /// Config: `origin` (top-left corner), `u` (to the top-right), `v` (to the bottom-left) as 3 numbers each in world units; `opacity` (1),
    /// `tint` (1 1 1), `brightness` (1: scale the UI's colors in the HDR scene), `double_sided` (false), `premultiplied` (false: the UI texture holds
    /// straight alpha), `depth_bias` (small, towards the camera), `curvature` (0 = flat; otherwise the angle in radians the panel's width spans around
    /// a cylinder whose axis runs along `v`, concave towards the viewer: a wrap-around display).
    void register_ui_nodes(NodeRegistry &registry, std::shared_ptr<UiLayerSources> sources);

    /// A world panel's geometry as the node and the pointer helper both read it.
    struct WorldPanelGeometry {
        glm::vec3 origin{0.0f};
        glm::vec3 u{1.0f, 0.0f, 0.0f};
        glm::vec3 v{0.0f, -1.0f, 0.0f};
    };
    /// Config values for a `ui.world_panel` node placed at `geometry` (merge them with the other properties).
    [[nodiscard]] PropertyBag world_panel_config(const WorldPanelGeometry &geometry, f64 opacity = 1.0);

} // namespace SFT::Renderer::Graph
