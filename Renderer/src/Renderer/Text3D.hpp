#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#pragma endregion

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <Async/Async.hpp>
#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/Scene.hpp>
#include <Renderer/Text/Text.hpp>
#include <Renderer/TextAtlas.hpp>

namespace SFT::Renderer {

    /// Where a text's origin sits: the transform of a `Text3dItem` places this point of the text.
    enum class Text3dAnchor : u8 {
        /// Left end of the first line's baseline (centered or right-aligned text is anchored at its center or right end instead).
        Baseline,
        Top,
        Middle,
        Bottom,
    };

    struct Text3dLayoutOptions {
        /// Wrap lines at this width, in ems; none = no wrapping.
        std::optional<f32> max_width_em;
        Text::TextAlignment alignment = Text::TextAlignment::Start;
        Text3dAnchor anchor = Text3dAnchor::Baseline;
        /// Extra space between lines as a multiple of the font's own line height (0 = the font's).
        f32 line_spacing = 0.0f;
    };

    /// One glyph of a 3D text, in text space: ems, x right, y up, origin at the anchor.
    struct Text3dGlyph {
        u64 font_id = 0;
        u32 glyph_id = 0;
        u32 units_per_em = 1000;
        /// The glyph's pen position (baseline origin, shaping offsets applied) in ems.
        glm::vec2 origin{0.0f};
        bool is_color = false;
        const Text::Font *font = nullptr;
        const Text::GlyphOutline *outline = nullptr;
    };

    /// A laid-out, shaped text ready to be placed in the world. Immutable and shareable: many `Text3dItem`s can point at one, and building it
    /// is the expensive part (shaping, outlines), so a text that does not change is laid out once.
    struct Text3dLayout {
        /// Keeps the fonts the glyphs point at alive.
        std::shared_ptr<const Text::ResolvedFontStack> stack;
        std::vector<Text3dGlyph> glyphs;
        /// Outlines the glyphs point into (stable addresses).
        std::unordered_map<u64, Text::GlyphOutline> outlines;
        /// Size of the text block in ems.
        glm::vec2 size{0.0f};
        bool synthetic_bold = false;
        bool synthetic_italic = false;
    };

    /// Lays `text` out in `stack` (its fonts, features, language and fallbacks) for 3D placement. Null when shaping fails.
    [[nodiscard]] std::shared_ptr<const Text3dLayout> make_text3d_layout(std::shared_ptr<const Text::ResolvedFontStack> stack, const ustr &text,
                                                                         const Text3dLayoutOptions &options = {});

    /// One text in the world.
    struct Text3dItem {
        std::shared_ptr<const Text3dLayout> layout;
        /// Text space -> world. x and y of the matrix are the text's right and up directions; the text lies in that plane.
        glm::mat4 transform{1.0f};
        /// World units per em (the height of the font size).
        f32 size = 1.0f;
        glm::vec4 color{1.0f};
        /// Turn to face the camera: the text keeps its position, scale and the transform's up/right *lengths*, but its axes follow the view.
        bool billboard = false;
        /// Identifies the item across frames, so each glyph's SDF/MSDF choice can keep its hysteresis (no flicker at the threshold).
        u32 id = 0;
    };

    struct Text3dSettings {
        /// Hide the parts of the text behind scene geometry. Without a scene depth buffer (no scene this frame) this has no effect.
        bool depth_test = true;
        /// Glyph quads drawn per frame at most.
        u32 max_glyphs = 1u << 16;
        /// `Auto` picks SDF or MSDF per glyph from its on-screen size; `Sdf` / `Msdf` force one.
        Text::RasterPreference raster = Text::RasterPreference::Auto;
        /// Glyphs smaller than this on screen (em height in pixels) are not drawn.
        f32 min_em_px = 0.75f;
    };

    /// The rendering of 3D text: world-space glyph quads from the shared glyph atlas.
    ///
    /// Each glyph is rasterized into the atlas as a signed distance field (cheap, smooth, but it rounds off sharp corners when magnified) or a
    /// multi-channel one (sharp corners at any magnification, a little noisier when tiny). Which one is decided *per glyph, per frame* from how
    /// large the glyph's em is on screen after projection -- distance, tilt, field of view and window size all count -- with hysteresis so a
    /// glyph on the threshold does not flicker. A big sign close up and the same sign across the street therefore each use the right field.
    class Text3dRenderer {
      public:
        Text3dRenderer();
        /// Out of line: `Pipeline` is only complete in Text3D.cpp.
        ~Text3dRenderer();
        Text3dRenderer(const Text3dRenderer &) = delete;
        Text3dRenderer &operator=(const Text3dRenderer &) = delete;

        /// An overlay pass drawing `items` over the frame. `camera_right` / `camera_up` are the view's axes in world space (for billboards).
        [[nodiscard]] OverlayPass make_overlay(std::shared_ptr<const std::vector<Text3dItem>> items, const glm::mat4 &view_projection,
                                               const glm::vec3 &camera_right, const glm::vec3 &camera_up, f32 near_plane,
                                               const Text3dSettings &settings);

        void release() noexcept;

      private:
        struct Pipeline;
        struct FrameState;

        [[nodiscard]] Core::RendererExpected<const Pipeline *> pipeline_for(RHI::RhiDevice &device, RHI::Format format, bool with_depth);

        Async::Mutex<std::unordered_map<u64, std::unique_ptr<Pipeline>>> pipelines_;
        /// The glyph atlas this renderer fills; created on first use for the device that draws.
        Async::Mutex<std::unique_ptr<TextAtlas>> atlas_;
        /// The raster format each glyph used last frame (key: item id and glyph index), for the threshold's hysteresis.
        Async::Mutex<std::unordered_map<u64, Text::RasterFormat>> format_memory_;
        RHI::RhiDevice *device_ = nullptr;
    };

    /// The raster format a glyph whose em measures `em_px` pixels on screen should use, given what it used last frame. Exposed for tests.
    [[nodiscard]] Text::RasterFormat select_text3d_format(f32 em_px, Text::RasterFormat previous, Text::RasterPreference preference) noexcept;

    /// The pixel size to rasterize a glyph at so it stays crisp at `em_px` on screen without re-rasterizing every frame as the camera moves:
    /// the next power of two, within [16, 256].
    [[nodiscard]] f32 text3d_raster_ppem(f32 em_px) noexcept;

    /// How many pixels one em measures on screen at `world_point` (the text's local x and y axes being `axis_x` / `axis_y`, world vectors that
    /// span one em), under `view_projection` and a viewport of `viewport_px`. 0 when the point is behind the camera.
    [[nodiscard]] f32 projected_em_px(const glm::mat4 &view_projection, const glm::vec2 &viewport_px, const glm::vec3 &world_point,
                                      const glm::vec3 &axis_x, const glm::vec3 &axis_y, f32 near_w) noexcept;

} // namespace SFT::Renderer
