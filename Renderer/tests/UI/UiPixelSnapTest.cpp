// snap_quad_to_pixels: fractional layout boxes land on whole pixels without turning circles into ellipses, losing thin lines, or leaving
// a border with sides of different weight.

#include <Renderer/UI/UiPixelSnap.hpp>

#include <cmath>
#include <cstdio>
#include <random>

namespace {
    using namespace SFT;
    using namespace SFT::UI;

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }
    bool whole(f32 v) { return v == std::round(v); }

    UiQuadInstance make(f32 x, f32 y, f32 w, f32 h, f32 radius = 0.0f) {
        UiQuadInstance q;
        q.position = {x, y};
        q.size = {w, h};
        q.corner_radius = glm::vec4{radius};
        q.kind = static_cast<f32>(UiQuadKind::Rect);
        return q;
    }
} // namespace

int main() {
    // Edges land on whole pixels, and boxes that shared an edge still share it.
    {
        UiQuadInstance a = make(10.3f, 5.6f, 20.4f, 8.2f);
        UiQuadInstance b = make(10.3f + 20.4f, 5.6f, 15.5f, 8.2f); // starts exactly where a ends
        snap_quad_to_pixels(a);
        snap_quad_to_pixels(b);
        check(whole(a.position.x) && whole(a.position.y) && whole(a.size.x) && whole(a.size.y), "box edges are whole pixels");
        check(a.position.x + a.size.x == b.position.x, "neighbouring boxes still share their edge (no gap, no overlap)");
    }
    // A circle keeps one diameter and its radius follows it (7.3 x 7.3 at a fractional origin must not become 8 x 7).
    for (const f32 fx : {0.0f, 0.2f, 0.4f, 0.5f, 0.6f, 0.9f}) {
        for (const f32 fy : {0.0f, 0.3f, 0.5f, 0.7f}) {
            UiQuadInstance dot = make(1.0f + fx, 1.0f + fy, 7.3f, 7.3f, 3.65f);
            snap_quad_to_pixels(dot);
            check(dot.size.x == dot.size.y, "a circle stays square");
            check(whole(dot.size.x) && whole(dot.position.x) && whole(dot.position.y), "a circle sits on the grid");
            check(dot.corner_radius.x == dot.size.x * 0.5f, "a circle stays fully round");
            check(std::abs((dot.position.x + dot.size.x * 0.5f) - (1.0f + fx + 3.65f)) <= 0.5f + 1e-4f, "a circle stays within half a pixel of its centre");
        }
    }
    // A pill (slider track, switch): whole thickness, fully round caps, long side on whole edges.
    {
        UiQuadInstance track = make(12.4f, 20.5f, 183.7f, 6.0f, 3.0f);
        snap_quad_to_pixels(track);
        check(whole(track.size.y) && track.size.y == 6.0f, "a pill keeps a whole thickness");
        check(track.corner_radius.x == 3.0f, "a pill keeps semicircular caps");
        check(whole(track.position.x) && whole(track.size.x) && whole(track.position.y), "a pill sits on the grid");

        UiQuadInstance odd = make(0.0f, 0.0f, 100.0f, 5.5f, 2.75f);
        snap_quad_to_pixels(odd);
        check(whole(odd.size.y) && odd.corner_radius.x * 2.0f == odd.size.y, "a fractional thickness becomes whole and the caps follow");

        UiQuadInstance vertical = make(30.2f, 4.4f, 6.0f, 90.3f, 3.0f);
        snap_quad_to_pixels(vertical);
        check(whole(vertical.size.x) && vertical.corner_radius.x == vertical.size.x * 0.5f, "a vertical pill snaps its width");
    }
    // A short fill (narrower than it is tall) of a rounded bar is still a capsule, not a distorted shape.
    {
        UiQuadInstance fill = make(5.0f, 5.0f, 2.6f, 6.0f, 3.0f);
        snap_quad_to_pixels(fill);
        check(fill.corner_radius.x * 2.0f == std::min(fill.size.x, fill.size.y), "a short fill keeps a radius that fits its box");
    }
    // Thin lines never vanish.
    {
        UiQuadInstance line = make(3.0f, 10.4f, 200.0f, 0.4f);
        snap_quad_to_pixels(line);
        check(line.size.y >= 1.0f, "a 0.4 px divider keeps a pixel");
        UiQuadInstance tiny = make(3.2f, 3.2f, 0.1f, 0.1f);
        snap_quad_to_pixels(tiny);
        check(tiny.size.x >= 1.0f && tiny.size.y >= 1.0f, "a tiny box keeps a pixel");
    }
    // Border widths: whole, at least one, zero stays zero, every side agrees.
    {
        UiQuadInstance box = make(2.5f, 2.5f, 40.0f, 20.0f, 4.0f);
        box.border_width = {1.5f, 0.4f, 2.0f, 0.0f};
        snap_quad_to_pixels(box);
        check(box.border_width.x == 2.0f && box.border_width.y == 1.0f && box.border_width.z == 2.0f && box.border_width.w == 0.0f,
              "border widths snap to whole pixels, non-zero stays non-zero, zero stays zero");
    }
    // A radius that is a design value (not fully round) is left alone.
    {
        UiQuadInstance card = make(1.3f, 1.3f, 100.4f, 60.2f, 12.0f);
        snap_quad_to_pixels(card);
        check(card.corner_radius.x == 12.0f && card.corner_radius.w == 12.0f, "a card's radius is not touched");
    }
    // Quads of other kinds, and invalid ones, are not touched.
    {
        UiQuadInstance other = make(1.3f, 1.3f, 9.4f, 9.4f);
        other.kind = 9.0f;
        const UiQuadInstance before = other;
        snap_quad_to_pixels(other);
        check(other.position == before.position && other.size == before.size, "an unknown kind keeps its geometry");
        UiQuadInstance empty = make(1.3f, 1.3f, 0.0f, 9.4f);
        snap_quad_to_pixels(empty);
        check(empty.size.x == 0.0f && empty.position.x == 1.3f, "an empty box is left alone");
        UiQuadInstance nan = make(std::nanf(""), 1.0f, 4.0f, 4.0f);
        snap_quad_to_pixels(nan);
        check(std::isnan(nan.position.x), "a non-finite box is left alone");
    }
    // Property: snapping twice changes nothing; everything lands on the grid; nothing moves more than a pixel; circles stay circles.
    {
        std::mt19937 rng{2024};
        std::uniform_real_distribution<f32> pos(-50.0f, 500.0f), size(0.3f, 120.0f);
        for (int i = 0; i < 20000; ++i) {
            const f32 w = size(rng);
            const f32 h = (i % 3 == 0) ? w : size(rng);
            const f32 radius = (i % 2 == 0) ? 0.5f * std::min(w, h) : std::min(w, h) * 0.25f;
            UiQuadInstance q = make(pos(rng), pos(rng), w, h, radius);
            const UiQuadInstance original = q;
            snap_quad_to_pixels(q);
            const UiQuadInstance once = q;
            snap_quad_to_pixels(q);
            check(q.position == once.position && q.size == once.size && q.corner_radius == once.corner_radius, "snapping is idempotent");
            check(whole(once.position.x) && whole(once.position.y) && whole(once.size.x) && whole(once.size.y), "random boxes land on the grid");
            check(std::abs(once.position.x - original.position.x) <= 1.0f && std::abs(once.position.y - original.position.y) <= 1.0f,
                  "no origin moves more than a pixel");
            check(std::abs(once.size.x - original.size.x) <= 1.5f && std::abs(once.size.y - original.size.y) <= 1.5f,
                  "no size changes by more than 1.5 pixels");
            if (i % 3 == 0 && radius >= 0.5f * std::min(w, h) - 0.01f) {
                check(once.size.x == once.size.y, "a random circle stays circular");
            }
            if (failures > 20) {
                break;
            }
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("UiPixelSnapTest passed");
    return 0;
}
