#pragma once

#include <Renderer/Text/Outline.hpp>
#include <Renderer/TextInstance.hpp>

#include <algorithm>
#include <cmath>
#include <glm/vec2.hpp>

namespace SFT::UI {

    /// Where a distance-field glyph can put ink, in surface pixels, worked out from its outline alone: the draw-order pass runs before the
    /// atlas has been asked for anything, and it needs the region the glyph can *change*, not the (mostly empty) quad around it.
    ///
    /// The text shader's coverage is `clamp(distance_to_edge_px + 0.5 + stem_darkening_px)`, where the distance is in screen pixels, so it is
    /// zero further than `0.5 + stem_darkening + embolden` pixels outside the outline. That is the outline's box, grown by that margin
    /// (`kInkMargin` covers the half pixel and the largest stem darkening, 0.22; synthetic bold adds `embolden_px`, which is also in the
    /// instance's darkening). The outline's control-point hull contains the outline, so the result is never smaller than the ink. Callers add
    /// their own anti-aliasing margin on top.
    ///
    /// This holds while the glyph is drawn at about its raster size (the shader's `max(0.5, ...)` on the distance scale only lets coverage
    /// reach the quad's edge when text is magnified by more than ~2.8x its raster size, which needs a size where the rasterizer would have had
    /// to shrink the glyph to fit its tile), so a glyph of more than 512 px has no bound.
    ///
    /// A slanted glyph leans about its baseline: a row at distance `d` from the baseline moves sideways by `oblique * d`.
    ///
    /// No bound is known (and false is returned) for a colour glyph (its extents come from the font, not the outline), a rotated glyph, an
    /// outline built by hand (no hull), or a glyph of more than 512 px; the caller must use a looser one.
    inline constexpr f32 kInkMargin = 0.75f;
    inline constexpr f32 kLargestKnownInkPixelSize = 512.0f;

    /// What the bound depends on besides the glyph's outline and pen position. Every glyph of a run of text shares it, so a caller walking a
    /// run builds it once and applies it to each glyph: the division is paid per run, not per glyph.
    struct GlyphInkScale {
        u32 units_per_em = 0;
        f32 pixel_size = 0.0f;
        f32 oblique = 0.0f;
        f32 embolden_px = 0.0f;
        glm::vec2 size{0.0f};
        /// Surface pixels per font unit, per axis.
        glm::vec2 per_unit{0.0f};
        f32 margin = kInkMargin;
        bool usable = false;

        /// Whether `glyph` can use this scale as it is.
        [[nodiscard]] bool matches(const Renderer::GlyphPlacement &glyph) const noexcept {
            return glyph.units_per_em == units_per_em && glyph.pixel_size == pixel_size && glyph.oblique == oblique &&
                   glyph.embolden_px == embolden_px && glyph.size == size;
        }

        [[nodiscard]] static GlyphInkScale make(const Renderer::GlyphPlacement &glyph) noexcept {
            GlyphInkScale scale;
            scale.units_per_em = glyph.units_per_em;
            scale.pixel_size = glyph.pixel_size;
            scale.oblique = glyph.oblique;
            scale.embolden_px = glyph.embolden_px;
            scale.size = glyph.size;
            scale.usable = glyph.units_per_em != 0 && glyph.pixel_size > 0.0f && glyph.pixel_size <= kLargestKnownInkPixelSize &&
                           std::isfinite(glyph.size.x) && std::isfinite(glyph.size.y) && std::isfinite(glyph.oblique) &&
                           std::isfinite(glyph.embolden_px);
            if (scale.usable) {
                scale.per_unit = glyph.size / static_cast<f32>(glyph.units_per_em);
                scale.margin = kInkMargin + std::max(glyph.embolden_px, 0.0f);
            }
            return scale;
        }

        /// The bound for `glyph`, which `matches` this scale. False if the glyph has none.
        [[nodiscard]] bool bounds(const Renderer::GlyphPlacement &glyph, glm::vec2 &out_lo, glm::vec2 &out_hi) const noexcept {
            if (!usable || glyph.outline == nullptr || !glyph.outline->hull_valid || glyph.format == Text::RasterFormat::Color ||
                glyph.rotation != 0.0f || !std::isfinite(glyph.position.x) || !std::isfinite(glyph.position.y)) {
                return false;
            }
            const glm::vec4 hull = glyph.outline->hull; // left, bottom, right, top (font units, y up)
            f32 left = glyph.position.x + hull.x * per_unit.x - margin;
            f32 right = glyph.position.x + hull.z * per_unit.x + margin;
            const f32 top = glyph.position.y - hull.w * per_unit.y - margin;
            const f32 bottom = glyph.position.y - hull.y * per_unit.y + margin;
            if (oblique != 0.0f) {
                const f32 lean = std::abs(oblique) * std::max({glyph.position.y - top, bottom - glyph.position.y, 0.0f});
                left -= lean;
                right += lean;
            }
            out_lo = {std::min(left, right), std::min(top, bottom)};
            out_hi = {std::max(left, right), std::max(top, bottom)};
            return true;
        }
    };

    [[nodiscard]] inline bool glyph_ink_bounds(const Renderer::GlyphPlacement &glyph, glm::vec2 &out_lo, glm::vec2 &out_hi) noexcept {
        return GlyphInkScale::make(glyph).bounds(glyph, out_lo, out_hi);
    }

} // namespace SFT::UI
