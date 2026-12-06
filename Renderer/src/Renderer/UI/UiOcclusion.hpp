#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace SFT::UI {

    /// Axis-aligned rectangle in surface pixels, as edges (not position + size) so cuts are exact.
    struct PixelRect {
        f32 x0 = 0.0f;
        f32 y0 = 0.0f;
        f32 x1 = 0.0f;
        f32 y1 = 0.0f;

        [[nodiscard]] constexpr bool empty() const noexcept { return !(x1 > x0) || !(y1 > y0); }
        [[nodiscard]] constexpr f32 area() const noexcept { return empty() ? 0.0f : (x1 - x0) * (y1 - y0); }
    };

    /// The part of an opaque, plain rectangle that is certainly drawn at full coverage with nothing of the shape's edge, border or
    /// antialiasing in it, as a rectangle on whole pixels. Whatever is drawn before it inside this rectangle ends up invisible: the shape
    /// writes opacity 1 over every pixel of it (straight-alpha Normal blend with source alpha 1 replaces the destination).
    ///
    /// The rectangle is the shape inset by `radius + border + margin` (the corner region, the border and the antialiasing ramp all lie
    /// within that distance of an edge), clipped to the shape's scissor, then shrunk inward to whole pixels. Whole pixels matter: the
    /// pieces that are drawn around a hole (`carve`) meet it on pixel lines, where antialiased coverage is exactly 0 or 1 per pixel, so no
    /// seam of double or missing coverage appears.
    ///
    /// @return The hole, or nothing if the inset shape is empty after clipping.
    [[nodiscard]] inline std::optional<PixelRect> occluder_hole(PixelRect shape, f32 radius_and_border, PixelRect scissor, f32 margin = 2.0f) noexcept {
        const f32 inset = std::max(radius_and_border, 0.0f) + margin;
        PixelRect hole{
            std::max(shape.x0 + inset, scissor.x0),
            std::max(shape.y0 + inset, scissor.y0),
            std::min(shape.x1 - inset, scissor.x1),
            std::min(shape.y1 - inset, scissor.y1),
        };
        hole.x0 = std::ceil(hole.x0);
        hole.y0 = std::ceil(hole.y0);
        hole.x1 = std::floor(hole.x1);
        hole.y1 = std::floor(hole.y1);
        if (hole.empty()) {
            return std::nullopt;
        }
        return hole;
    }

    /// Splits `shape` into the disjoint rectangles that remain after removing `holes` (each already on whole pixels), appending them to
    /// `out`. Each hole splits every remaining piece into at most four, so the result is bounded by `max_pieces`: holes are applied
    /// largest first, and a hole whose cut would take the count past the budget is skipped (cutting that finely costs more draws than the
    /// overdraw it saves). Skipping a hole is always safe: it only means some hidden pixels are drawn after all. Returns false if any hole
    /// was skipped for that reason.
    ///
    /// Only the rectangle part of `shape` that a hole touches is cut, along the hole's own whole-pixel edges; `shape`'s outer edges are
    /// untouched, so a shape with fractional edges keeps its exact antialiased outline.
    inline bool carve(PixelRect shape, std::span<const PixelRect> input_holes, std::vector<PixelRect> &out, usize max_pieces = 16) {
        // Biggest holes first, and a hole inside a bigger one adds nothing: cutting around small holes before the large one that contains
        // them would split the shape into pieces that the large cut then throws away, spending the piece budget on nothing.
        thread_local std::vector<PixelRect> holes;
        holes.clear();
        holes.insert(holes.end(), input_holes.begin(), input_holes.end());
        std::ranges::sort(holes, [](const PixelRect &a, const PixelRect &b) { return a.area() > b.area(); });
        usize kept = 0;
        for (usize i = 0; i < holes.size(); ++i) {
            const PixelRect candidate = holes[i];
            bool covered = false;
            for (usize k = 0; k < kept && !covered; ++k) {
                covered = candidate.x0 >= holes[k].x0 && candidate.y0 >= holes[k].y0 && candidate.x1 <= holes[k].x1 && candidate.y1 <= holes[k].y1;
            }
            if (!covered) {
                holes[kept++] = candidate;
            }
        }
        holes.resize(kept);

        const usize first = out.size();
        out.push_back(shape);
        bool all_applied = true;
        thread_local std::vector<PixelRect> before;
        for (const PixelRect &hole : holes) {
            before.assign(out.begin() + static_cast<std::ptrdiff_t>(first), out.end());
            const usize count = out.size();
            for (usize i = first; i < count; ++i) {
                const PixelRect piece = out[i];
                const PixelRect overlap{std::max(piece.x0, hole.x0), std::max(piece.y0, hole.y0), std::min(piece.x1, hole.x1), std::min(piece.y1, hole.y1)};
                if (overlap.empty()) {
                    continue;
                }
                // The piece minus the overlap: left and right strips, then top and bottom strips between them. The original is replaced by
                // the first strip that exists (or marked empty) and the rest are appended.
                const PixelRect strips[4] = {
                    {piece.x0, piece.y0, overlap.x0, piece.y1},     // left, full height
                    {overlap.x1, piece.y0, piece.x1, piece.y1},     // right, full height
                    {overlap.x0, piece.y0, overlap.x1, overlap.y0}, // above the overlap
                    {overlap.x0, overlap.y1, overlap.x1, piece.y1}, // below the overlap
                };
                bool replaced = false;
                for (const PixelRect &strip : strips) {
                    if (strip.empty()) {
                        continue;
                    }
                    if (!replaced) {
                        out[i] = strip;
                        replaced = true;
                    } else {
                        out.push_back(strip);
                    }
                }
                if (!replaced) {
                    out[i] = PixelRect{}; // wholly covered
                }
            }
            // Drop the emptied pieces so the count reflects what will be drawn.
            const auto live_end = std::remove_if(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [](const PixelRect &r) { return r.empty(); });
            out.erase(live_end, out.end());
            if (out.size() - first > max_pieces) {
                out.resize(first);
                out.insert(out.end(), before.begin(), before.end()); // undo this hole's cut and move on to the smaller ones
                all_applied = false;
            }
        }
        return all_applied;
    }

} // namespace SFT::UI
