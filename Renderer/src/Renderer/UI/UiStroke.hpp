#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <algorithm>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <vector>
#pragma endregion

#include <Renderer/UI/CustomElement.hpp>
#include <Renderer/UI/Style.hpp>
#include <Renderer/UI/UiColor.hpp>

using std::vector;

namespace SFT::UI {

    /// Line-cap style for a stroked polyline. Only `Round` is implemented today — every stroke is
    /// drawn as round-capped capsules regardless of this value (see UiStrokePipeline's doc comment);
    /// the other values are reserved for a future stage.
    enum class StrokeCapKind : u32 { Round = 0, Butt = 1, Square = 2 };

    /// Join style between consecutive polyline segments. Only `Round` is implemented today: two
    /// capsule segments sharing an endpoint already overlap into a seamless round join with no extra
    /// geometry, so no dedicated join instance is needed. `Miter`/`Bevel` are reserved for a future
    /// stage.
    enum class StrokeJoinKind : u32 { Round = 0, Miter = 1, Bevel = 2 };

    /// One color of a stroke gradient.
    struct StrokeGradientStop {
        /// Straight alpha, components in `space`.
        glm::vec4 color{1.0f};
        /// 0..1 along the ramp (stops need not be sorted).
        f32 position = 0.0f;
        ColorSpace space = ColorSpace::Srgb;
    };

    /// A gradient along or across a stroke, instead of its flat `color`.
    ///
    /// `Along` runs the ramp down the path's own length (a stroke that fades out, a progress ring, a comet tail). Long segments are split
    /// into pieces (about `kAlongStepsPerSpan` per span between stops, at most `kMaxPiecesPerSegment` per segment) and each piece blends
    /// between the ramp's colors at its two ends, so any number of stops comes out right to within a piece.
    /// `Across` runs it from the stroke's left edge to its right edge, relative to the direction of travel (tubes, neon lines, ribbons).
    /// Up to three stops draw in one pass; more are drawn as strips across the stroke, `kAcrossStripsPerSpan` strips per span between stops,
    /// at most `kMaxStrips` in all (so any number of stops, within that budget, is exact).
    /// The colors are mixed in `interpolation` (Oklab by default); a color's alpha is its own, so a ramp can fade to transparent.
    struct StrokeGradient {
        static constexpr usize kAlongStepsPerSpan = 24;
        static constexpr usize kMaxPiecesPerSegment = 128;
        static constexpr usize kAcrossStripsPerSpan = 4;
        static constexpr usize kMaxStrips = 32;
        enum class Mode : u32 { None = 0, Along = 1, Across = 2 };
        Mode mode = Mode::None;
        std::vector<StrokeGradientStop> stops;
        ColorInterpolation interpolation{};
        /// `Along`: the arc length in pixels over which the ramp runs from 0 to 1; 0 = the whole path.
        f32 length_px = 0.0f;
        /// `Along`: when the ramp reaches 1, start it over instead of holding the last color.
        bool repeat = false;
    };

    /// The color (linear sRGB, straight alpha) of `gradient` at ramp position `t`.
    [[nodiscard]] inline glm::vec4 sample_stroke_gradient(const StrokeGradient &gradient, f32 t) {
        if (gradient.stops.empty()) {
            return glm::vec4{0.0f};
        }
        std::vector<StrokeGradientStop> ordered = gradient.stops;
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const StrokeGradientStop &a, const StrokeGradientStop &b) { return a.position < b.position; });
        const auto linear = [](const StrokeGradientStop &stop) { return convert(stop.color, stop.space, ColorSpace::SrgbLinear); };
        if (ordered.size() == 1 || t <= ordered.front().position) {
            return linear(ordered.front());
        }
        if (t >= ordered.back().position) {
            return linear(ordered.back());
        }
        usize next = 1;
        while (next + 1 < ordered.size() && ordered[next].position <= t) {
            ++next;
        }
        const StrokeGradientStop &from = ordered[next - 1];
        const StrokeGradientStop &to = ordered[next];
        const f32 span = std::max(to.position - from.position, 1.0e-5f);
        return mix(linear(from), linear(to), std::clamp((t - from.position) / span, 0.0f, 1.0f), gradient.interpolation,
                   ColorSpace::SrgbLinear, ColorSpace::SrgbLinear);
    }

    struct StrokeStyle {
        Color color{0.0, 0.0, 0.0, 1.0};
        f32 width = 1.0f;

        /// Replaces `color` with a ramp along or across the stroke when its mode is not `None`.
        StrokeGradient gradient{};

        /// AA feather width in pixels, added on top of `width` as extra (empty) vertex-geometry
        /// padding for the antialiasing gradient to fall off into. `0` means "derive AA purely from
        /// fwidth()", matching UiQuadInstance's own no-padding convention — the crisp default used for
        /// axis/gridlines. A caller-set value gives data lines a wider, more stylized soft edge.
        f32 feather_px = 0.0f;

        /// Dash pattern lengths in pixels, measured along the polyline's arc length. `dash_length ==
        /// 0` means solid (no dashing).
        f32 dash_length = 0.0f;
        f32 dash_gap = 0.0f;

        StrokeCapKind cap = StrokeCapKind::Round;
        StrokeJoinKind join = StrokeJoinKind::Round;

        /// Snaps the segment's centerline to the pixel grid for a crisp 1px hairline, instead of a
        /// fwidth()-blurred half-pixel-offset line. Only meaningful for (near-)axis-aligned segments —
        /// intended for axis/gridlines, never for data series (snapping data would misrepresent it).
        bool snap_to_pixel_grid = false;

        /// `0` disables it; a positive value routes this path through `Renderer::add_ui_glow_bloom_passes`
        /// instead of the normal batched stroke stream — the path is rendered alone into its own small
        /// offscreen texture, run through the engine's real bloom downsample/upsample/composite chain
        /// (the same one the main scene's HDR bright-pass bloom uses, RendererBloom.cpp), then composited
        /// back as a textured quad. This is real bloom, not an approximation, so it costs a handful of
        /// extra render-graph passes per glowing path — expected to flag a few series/axis lines, not be
        /// the default for ordinary strokes. Value scales the composite's bloom intensity.
        f32 glow_intensity = 0.0f;
    };

    // Field order must byte-match Shaders/ui_stroke.slang's UiStrokeInstance exactly (see the comment
    // there). One instance draws one polyline segment as a capsule; UI::stroke_polyline() (Context.hpp)
    // expands a whole polyline into N-1 of these.
    struct UiStrokeInstance {
        glm::vec2 p0{0.0f};
        glm::vec2 p1{0.0f};
        glm::vec4 color{1.0f};
        f32 half_width = 0.5f;
        f32 feather_px = 0.0f;
        f32 dash_length = 0.0f;
        f32 dash_gap = 0.0f;
        f32 dash_phase = 0.0f;
        f32 snap_to_pixel_grid = 0.0f;
        /// Bit 0: no round cap at `p0`; bit 1: none at `p1`. Set on the pieces a segment was split into so they tile without overlapping.
        f32 cut_flags = 0.0f;
        f32 _pad1 = 0.0f;
        /// Gradient strokes (`StrokeStyle::gradient`), linear sRGB straight alpha. `gradient_mode` 0 = the flat `color`; 1 = along: `color` at
        /// `p0` blending to `color_end` at `p1`; 2 = across: `color` at the left edge, `color_mid` at `gradient_mid` (0..1 across), `color_end`
        /// at the right edge, left and right as seen travelling from `p0` to `p1`; 3 = one strip of an across ramp with any number of
        /// colors: only the part from `gradient_mid` to `gradient_hi` across the stroke is drawn, blending `color` -> `color_end` over it.
        glm::vec4 color_end{1.0f};
        glm::vec4 color_mid{1.0f};
        f32 gradient_mode = 0.0f;
        f32 gradient_mid = 0.5f;
        f32 gradient_hi = 1.0f;
        f32 _pad3 = 0.0f;
    };
    static_assert(sizeof(UiStrokeInstance) == 112, "UiStrokeInstance must stay byte-for-byte what Shaders/ui_stroke.slang declares");

    // One polyline within a Context::stroke_paths() call. `points` are in the stroked element's own
    // local space (relative to its top-left) until Context::finish_frame()'s resolve pass offsets
    // them by the element's resolved bounding box.
    struct StrokePath {
        vector<glm::vec2> points;
        StrokeStyle style;
    };

    // The Clay CUSTOM-render-command payload behind Context::stroke_paths()/stroke_polyline() — see
    // UiCustomCommandKind's own doc comment (CustomElement.hpp) for why `command_kind` must stay the
    // first member. Multiple paths share one Clay leaf element (one bounding box, one scissor/paint
    // order) specifically so a chart widget can draw axis lines, gridlines, and every data series
    // inside the same plot rect in a single call — Clay's ordinary box-model layout has no way to
    // overlay multiple *sibling* elements at the same rect (each sibling gets its own position in the
    // parent's flow), and reaching for `FloatingConfig` (Style.hpp) to force an overlay per line would
    // fight that same box model instead of sidestepping it, plus bring its own scissor-inheritance and
    // paint-order questions into what should be a single, ordinary draw call.
    struct StrokePolylineData {
        UiCustomCommandKind command_kind = UiCustomCommandKind::Stroke;

        vector<StrokePath> paths;
    };

} // namespace SFT::UI
