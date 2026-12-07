#pragma once

#include <Renderer/UI/UiQuad.hpp>

#include <algorithm>
#include <cmath>

namespace SFT::UI {

    /// Rounds a rectangle quad to the device pixel grid, so that no side of a box, border, slider track or radio dot is left half covered.
    ///
    /// A layout box with fractional edges (a slider thumb at 37.4 px, a switch track 41.3 px wide, anything centred in an odd space) is
    /// anti-aliased differently on each side: the left edge covers 60% of its pixel, the right edge 30%, so the shape looks lopsided and a
    /// 1 px border changes weight from one side to the other. Browsers snap boxes for the same reason. This does the same, in framebuffer
    /// pixels, on a quad that is already scaled:
    ///
    ///   * the four edges are rounded independently (not the size), so neighbours that share an edge still share it and no gap opens;
    ///   * a box with a non-zero size keeps at least one pixel of it, so a 0.4 px divider does not vanish;
    ///   * a circle (a square-ish box whose corners are all fully round) keeps one common integer diameter around its true centre, since
    ///     rounding each edge on its own could turn a 7.3 px dot into an 8 x 7 ellipse; its radii follow the snapped size;
    ///   * a pill (a bar whose short side is fully round: slider track, switch) snaps its short side to a whole thickness and the radius to
    ///     half of it, so the caps stay semicircles;
    ///   * border widths snap to whole pixels, at least 1 for any non-zero width (CSS does the same), so all four sides of a border agree.
    ///
    /// Corner radii that are not fully round are left alone: they are a design value, not a coverage problem.
    ///
    /// Only `Rect` and image quads are touched; a quad of any other kind keeps its geometry.
    inline void snap_quad_to_pixels(UiQuadInstance &quad) noexcept {
        const auto kind = static_cast<UiQuadKind>(static_cast<u32>(quad.kind));
        if (kind != UiQuadKind::Rect && kind != UiQuadKind::Image && kind != UiQuadKind::ImageNearest) {
            return;
        }
        const f32 w = quad.size.x;
        const f32 h = quad.size.y;
        if (!(w > 0.0f) || !(h > 0.0f) || !std::isfinite(quad.position.x) || !std::isfinite(quad.position.y) || !std::isfinite(w) ||
            !std::isfinite(h)) {
            return;
        }

        // Whole border widths first; a quad with a border is never "fully round with no stroke" in a way that matters for the size rules.
        for (i32 i = 0; i < 4; ++i) {
            if (quad.border_width[i] > 0.0f) {
                quad.border_width[i] = std::max(1.0f, std::round(quad.border_width[i]));
            }
        }

        const f32 half_min = 0.5f * std::min(w, h);
        constexpr f32 kRoundSlack = 0.01f;
        const bool round_corners = quad.corner_shape_codes == 0u;
        const bool fully_round = round_corners && quad.corner_radius.x >= half_min - kRoundSlack &&
                                 quad.corner_radius.y >= half_min - kRoundSlack && quad.corner_radius.z >= half_min - kRoundSlack &&
                                 quad.corner_radius.w >= half_min - kRoundSlack;

        f32 x0 = std::round(quad.position.x);
        f32 y0 = std::round(quad.position.y);
        f32 x1 = std::round(quad.position.x + w);
        f32 y1 = std::round(quad.position.y + h);

        if (fully_round && std::abs(w - h) < 1.0f) {
            // A circle: one diameter, centred where the layout centred it.
            const f32 diameter = std::max(1.0f, std::round(0.5f * (w + h)));
            x0 = std::round(quad.position.x + 0.5f * w - 0.5f * diameter);
            y0 = std::round(quad.position.y + 0.5f * h - 0.5f * diameter);
            x1 = x0 + diameter;
            y1 = y0 + diameter;
        } else if (fully_round) {
            // A pill: a whole thickness on the short side, centred; the long side rounds edge by edge.
            if (w >= h) {
                const f32 thickness = std::max(1.0f, std::round(h));
                y0 = std::round(quad.position.y + 0.5f * h - 0.5f * thickness);
                y1 = y0 + thickness;
            } else {
                const f32 thickness = std::max(1.0f, std::round(w));
                x0 = std::round(quad.position.x + 0.5f * w - 0.5f * thickness);
                x1 = x0 + thickness;
            }
        }
        // Never lose a visible box to rounding.
        if (x1 <= x0) {
            x1 = x0 + 1.0f;
        }
        if (y1 <= y0) {
            y1 = y0 + 1.0f;
        }

        if (fully_round) {
            const f32 radius = 0.5f * std::min(x1 - x0, y1 - y0);
            quad.corner_radius = glm::vec4{radius};
        }
        quad.position = {x0, y0};
        quad.size = {x1 - x0, y1 - y0};
    }

} // namespace SFT::UI
