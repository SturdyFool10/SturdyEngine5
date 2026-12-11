#pragma once

// A live 3D view inside a UI: an editor viewport, an inventory model preview, a minimap, a rear-view mirror, a security-camera monitor.
//
// `SceneViewport` owns an off-screen render target the size of the UI element that shows it, follows that element's size (resizing the target when
// the layout changes), and renders a scene from any camera into it on demand. The UI shows the target's texture with an ordinary image element
// (`ctx.image(decl, viewport.texture())`). Because it is a full renderer frame into its own target, the view has everything a normal view has:
// lighting, shadows, post-processing, its own render settings and its own renderables.
//
// ```cpp
// UI::SceneViewport preview{renderer, surface, {.label = "model preview"}};
// // each frame, before the frame that draws the UI:
// preview.ensure({elem_width, elem_height});
// preview.render(view_desc, frame_index);
// // in the UI builder:
// ctx.image(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(w), UI::SizingAxis::fixed(h)}}, preview.texture());
// ```
//
// Call `render` between frames (not from inside a frame feature or a graph node: a frame cannot start another frame). To compose a 3D view
// *into* a frame instead, use the node graph (`GraphFrameHost`).

#include <Foundation/Foundation.hpp>

#include <string>

#include <Core/Core.hpp>
#include <Renderer/RendererModule.hpp>

namespace SFT::UI {

    struct SceneViewportOptions {
        std::string label = "scene viewport";
        /// Mip chain for the target (1 = none, `~0u` = full); minification of a large view into a small element looks better with mips.
        u32 mip_levels = 1;
        /// MSAA samples of the view's own frame are set through the view's render settings; this is only the target's format preference.
        bool hdr = false;
    };

    class SceneViewport {
      public:
        SceneViewport(Renderer::Renderer &renderer, Core::RenderSurfaceHandle surface, SceneViewportOptions options = {});
        ~SceneViewport();
        SceneViewport(const SceneViewport &) = delete;
        SceneViewport &operator=(const SceneViewport &) = delete;

        /// Makes the target exactly `extent` pixels (creating it, or resizing it when the size changed). Returns false when it could not.
        [[nodiscard]] bool ensure(Core::Extent2D extent);

        /// Renders `view` into the target as a complete frame. The frame size is the target's.
        [[nodiscard]] Core::RendererResult render(const Renderer::RenderViewDesc &view, u64 frame_index);

        /// Queues `view` to render into the target as part of the next frame the renderer renders (`Renderer::queue_view`), so the frame that shows the
        /// texture needs no separate `render` call, and it may be called from inside a UI build. Returns false when the viewport has no target yet.
        /// The target changes when that frame starts, so the texture holds the previous view until then.
        [[nodiscard]] bool queue(const Renderer::RenderViewDesc &view, u64 frame_index);

        /// The texture the UI shows (invalid until `ensure` succeeded).
        [[nodiscard]] Renderer::TextureHandle texture() const;
        [[nodiscard]] Core::Extent2D extent() const noexcept { return extent_; }
        [[nodiscard]] bool ready() const noexcept { return static_cast<bool>(target_); }

        /// Destroys the target now (the destructor does the same; call it first if the renderer is shutting down).
        void release() noexcept;

      private:
        [[nodiscard]] Renderer::RenderFrameDesc frame_desc(const Renderer::RenderViewDesc &view, u64 frame_index) const;
        Renderer::Renderer *renderer_ = nullptr;
        Core::RenderSurfaceHandle surface_{};
        SceneViewportOptions options_;
        Renderer::OffscreenRenderTargetHandle target_{};
        Core::Extent2D extent_{};
    };

} // namespace SFT::UI
