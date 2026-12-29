#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <functional>
#include <string>
#include <vector>
#pragma endregion

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include <Renderer/Text/Error.hpp>
#include <Renderer/Text/Layout.hpp>
#include <Renderer/Text/Outline.hpp>

namespace SFT::Text {

    /// Text as vector geometry: every glyph's outline, positioned where the layout puts it, in a coordinate system a modeling tool can take.
    ///
    /// This is the data side of "turn this text into a shape". The engine lays the text out, shapes it with the stack's fonts (features,
    /// variations, fallbacks) and hands over the contours; what an application builds from them -- an extruded mesh, a bevelled logo, a CNC
    /// toolpath, an SVG -- is the application's. Nothing here depends on the renderer.
    ///
    /// Coordinates are in ems (1 = the font size), x to the right, **y up**, with the first line's baseline at y = 0 and later lines below
    /// it (negative y). Multiply by a point size to get world or paper units.
    struct VectorGlyph {
        u32 glyph_id = 0;
        /// Byte offset in the source text of the cluster this glyph belongs to.
        u32 cluster = 0;
        /// Zero-based line the glyph was laid out on.
        usize line = 0;
        /// The stack's id for the font the glyph came from (`FontStack::primary_font_id`, `emoji_font_id`, a fallback's `font_id`).
        u64 font_id = 0;
        /// Where the glyph's origin (pen position on the baseline, offsets applied) sits in text space.
        glm::vec2 origin{0.0f};
        /// A colour (emoji) glyph: its contours are the monochrome outline, if the font has one, and usually empty.
        bool is_color = false;
        /// The outline in text space: `OutlineSegment` coordinates already scaled to ems and translated by `origin`. Closed implicitly.
        vector<Contour> contours;
        /// minx, miny, maxx, maxy of the contours' points (control points included); meaningful only when `has_bounds`.
        glm::vec4 bounds{0.0f};
        bool has_bounds = false;
    };

    struct TextVectorShape {
        vector<VectorGlyph> glyphs;
        /// minx, miny, maxx, maxy over every glyph.
        glm::vec4 bounds{0.0f};
        bool has_bounds = false;
        /// The layout's line metrics, in ems.
        f32 ascender = 0.0f;
        f32 descender = 0.0f;
        f32 line_height = 1.0f;
        usize line_count = 0;
        /// The widest line's advance, in ems.
        f32 advance_width = 0.0f;
    };

    /// Lays `text` out in `fonts` and returns every glyph's outline in text space (see `VectorGlyph`).
    [[nodiscard]] TextExpected<TextVectorShape> text_vector_shape(const FontStack &fonts, const ustr &text,
                                                                  const TextLayoutOptions &options = {});

    /// A contour turned into a polygon.
    struct FlatContour {
        vector<glm::vec2> points;
        /// Shoelace area: positive for counter-clockwise (y up). Combined with `hole` it tells orientation conventions apart between
        /// TrueType (outer contours clockwise) and CFF/PostScript (counter-clockwise) fonts.
        f32 signed_area = 0.0f;
        /// Enclosed by an odd number of the glyph's other contours: a counter (the inside of an `o`) rather than an outer boundary.
        bool hole = false;
    };

    /// Flattens a glyph's curves to straight segments no further than `tolerance` (in ems; 0.001 is 1/1000 of the font size) from the true
    /// curve, and works out which contours are holes.
    [[nodiscard]] vector<FlatContour> flatten_glyph(const VectorGlyph &glyph, f32 tolerance = 0.001f);

    /// Flattens one contour (no hole detection).
    [[nodiscard]] vector<glm::vec2> flatten_contour(const Contour &contour, f32 tolerance = 0.001f);

    /// Applies `map` to every point of the shape -- on-curve and control points alike -- and refreshes the bounds: the hook for bending text
    /// along a path, inflating it, shearing it. Mapping the control points of a Bezier is exact for affine maps and approximate for the rest;
    /// for a strong warp, flatten first (`flatten_glyph`) and warp the polygon.
    void transform_shape(TextVectorShape &shape, const std::function<glm::vec2(glm::vec2)> &map);

    /// The shape as an SVG path (`M`, `L`, `Q`, `C`, `Z` commands), `scale` units per em, y flipped to SVG's downward axis. One path for the
    /// whole text, fill-rule `nonzero`.
    [[nodiscard]] string to_svg_path(const TextVectorShape &shape, f32 scale = 1.0f);

} // namespace SFT::Text
