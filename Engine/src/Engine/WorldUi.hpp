#pragma once

#include <Foundation/Foundation.hpp>

#include <memory>
#include <optional>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <Async/Mutex.hpp>
#include <Ecs/Component.hpp>
#include <Ecs/Entity.hpp>
#include <Engine/EcsRendering.hpp>
#include <Engine/UiTree.hpp>
#include <Renderer/Graph/FrameHost.hpp>
#include <Renderer/Graph/UiNodes.hpp>
#include <Renderer/UI/UiWorld.hpp>

/// UI placed in the 3D world, from the ECS.
///
/// Give an entity a `UiTree` that draws into an off-screen target (`UiOffscreenTarget`), a `WorldTransform` and a `WorldUiPanel`, and its UI
/// appears in the scene: a flat or curved panel at the entity's transform (centered on it, facing the transform's +Z, `size` meters across), composited
/// into the frame by the node render graph, hidden by whatever stands in front of it. The engine keeps the graph nodes in step with the entities
/// (adding, moving, hiding and removing panels), and provides pointer routing: point a ray at the panels (`point`) or a screen pixel through a camera
/// (`point_from_screen`) and the nearest panel under it receives the pointer as ordinary UI input.
///
/// ```cpp
/// auto target = engine.create_offscreen_render_target({.width = 512, .height = 288});
/// world.spawn(Engine::UiTree{{.name = "monitor", .target = Engine::UiOffscreenTarget{*target}, .builder = draw_monitor}},
///             Engine::WorldTransform{glm::translate(glm::mat4{1.0f}, glm::vec3{0, 1.5f, -2})},
///             Engine::WorldUiPanel{.size = {1.6f, 0.9f}});
/// // every frame: engine.update(dt); engine.render_ui_tree_targets(); render the frame.
/// // pointer: engine.world_ui().point_from_screen(view_projection, camera_position, mouse_pixel, framebuffer_size, mouse_down);
/// ```
namespace SFT::Engine {

    class Engine;

    struct WorldUiPanel {
        /// Width and height in world units (meters).
        glm::vec2 size{1.6f, 0.9f};
        f32 opacity = 1.0f;
        /// Scales the UI's colors in the HDR scene (1 = the UI's white is the scene's 1.0).
        f32 brightness = 1.0f;
        /// 0 = flat; otherwise the angle in radians the width spans around a vertical cylinder (a wrap-around display).
        f32 curvature = 0.0f;
        bool double_sided = false;
        bool visible = true;
        /// The panel receives pointer input from `WorldUi::point*`.
        bool interactive = true;
    };

    struct WorldUiHit {
        Ecs::Entity entity{};
        /// The pointer position on the panel's UI, in the UI's pixels.
        glm::vec2 pixel{0.0f};
        /// Distance along the ray (in units of the ray direction's length).
        f32 distance = 0.0f;
    };

    class WorldUi {
      public:
        WorldUi();
        ~WorldUi();
        WorldUi(const WorldUi &) = delete;
        WorldUi &operator=(const WorldUi &) = delete;

        /// Keeps the graph in step with the entities (called by `Engine::update`, after the UI trees built).
        void sync(Engine &engine);
        /// Releases GPU objects; call while the renderer is alive (the engine does).
        void shutdown() noexcept;

        /// The nearest interactive panel a ray meets.
        [[nodiscard]] std::optional<WorldUiHit> pick(glm::vec3 origin, glm::vec3 direction) const;
        /// Points at the nearest panel under the ray and drives its UI tree's pointer (`down` = the button is held); every other panel's pointer leaves.
        std::optional<WorldUiHit> point(glm::vec3 origin, glm::vec3 direction, bool down);
        /// The same through a camera: `screen_pixel` in a framebuffer of `frame_extent` pixels, `view_projection` the camera's matrix.
        std::optional<WorldUiHit> point_from_screen(const glm::mat4 &view_projection, glm::vec3 camera_position, glm::vec2 screen_pixel, glm::vec2 frame_extent, bool down,
                                                    bool reversed_z = false);

        [[nodiscard]] usize panel_count() const;
        /// The graph the panels live in, for applications that add their own nodes beside them.
        [[nodiscard]] std::shared_ptr<Renderer::Graph::GraphDefinition> definition() const;

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

} // namespace SFT::Engine

SFT_ECS_COMPONENT(SFT::Engine::WorldUiPanel, "sturdy.engine.world_ui_panel");
