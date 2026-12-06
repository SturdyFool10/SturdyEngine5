// UiOcclusion: carving the hidden part out of a plain rectangle must remove exactly what an opaque rectangle above it covers: pieces are
// disjoint, never overlap a hole, and cover every other pixel of the shape exactly once (so no seam, no gap, no double blend).

#include <Renderer/UI/UiOcclusion.hpp>

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {
    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    using SFT::UI::PixelRect;

    // Number of pieces whose pixel (cx, cy) center lies inside them.
    int coverage(const std::vector<PixelRect> &pieces, float cx, float cy) {
        int n = 0;
        for (const PixelRect &p : pieces) {
            if (cx >= p.x0 && cx < p.x1 && cy >= p.y0 && cy < p.y1) {
                ++n;
            }
        }
        return n;
    }
    bool in_rect(const PixelRect &r, float cx, float cy) { return cx >= r.x0 && cx < r.x1 && cy >= r.y0 && cy < r.y1; }
} // namespace

int main() {
    std::mt19937 rng{2024};
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };

    // Random shapes (whole-pixel, so pixel centers can be enumerated) and random whole-pixel holes, possibly overlapping each other.
    for (int trial = 0; trial < 3000; ++trial) {
        const PixelRect shape{static_cast<float>(pick(10)), static_cast<float>(pick(10)), static_cast<float>(20 + pick(30)), static_cast<float>(20 + pick(30))};
        std::vector<PixelRect> holes;
        const int hole_count = pick(4);
        for (int h = 0; h < hole_count; ++h) {
            const int x0 = pick(60), y0 = pick(60);
            holes.push_back(PixelRect{static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x0 + 1 + pick(40)), static_cast<float>(y0 + 1 + pick(40))});
        }
        std::vector<PixelRect> pieces;
        SFT::UI::carve(shape, holes, pieces, 1000);
        for (int y = -2; y < 62; ++y) {
            for (int x = -2; x < 62; ++x) {
                const float cx = static_cast<float>(x) + 0.5f, cy = static_cast<float>(y) + 0.5f;
                bool hidden = false;
                for (const PixelRect &h : holes) {
                    hidden = hidden || in_rect(h, cx, cy);
                }
                const int expected = (in_rect(shape, cx, cy) && !hidden) ? 1 : 0;
                const int got = coverage(pieces, cx, cy);
                if (got != expected) {
                    std::fprintf(stderr, "trial %d pixel (%d,%d): expected %d got %d\n", trial, x, y, expected, got);
                    check(false, "every shape pixel outside the holes is covered exactly once, nothing else");
                    trial = 3000;
                    x = 62;
                    y = 62;
                }
            }
        }
    }

    // A fractional outer edge is preserved: pieces stay inside the shape and the cut lines are the hole's whole-pixel edges.
    {
        const PixelRect shape{0.25f, 0.5f, 100.75f, 50.5f};
        const PixelRect hole{10.0f, 10.0f, 90.0f, 40.0f};
        std::vector<PixelRect> pieces;
        check(SFT::UI::carve(shape, {&hole, 1}, pieces), "a single hole stays within the piece budget");
        float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
        for (const PixelRect &p : pieces) {
            min_x = std::min(min_x, p.x0);
            min_y = std::min(min_y, p.y0);
            max_x = std::max(max_x, p.x1);
            max_y = std::max(max_y, p.y1);
        }
        check(min_x == 0.25f && min_y == 0.5f && max_x == 100.75f && max_y == 50.5f, "the pieces' bounds are the original shape's exact edges");
    }

    // Budget: holes that would take the piece count past the limit are skipped, the caller is told, and what is drawn still has no gaps
    // and no overlaps (skipping a hole only draws hidden pixels).
    {
        const PixelRect shape{0, 0, 200, 200};
        std::vector<PixelRect> holes;
        for (int i = 0; i < 12; ++i) {
            holes.push_back(PixelRect{static_cast<float>(10 + i * 15), static_cast<float>(10 + (i % 3) * 50), static_cast<float>(14 + i * 15), static_cast<float>(40 + (i % 3) * 50)});
        }
        std::vector<PixelRect> pieces;
        const bool all = SFT::UI::carve(shape, holes, pieces, 6);
        check(!all && pieces.size() <= 6 && !pieces.empty(), "over budget: some holes skipped, count within the limit");
        bool ok = true;
        for (int y = 0; y < 200 && ok; ++y) {
            for (int x = 0; x < 200 && ok; ++x) {
                const float cx = static_cast<float>(x) + 0.5f, cy = static_cast<float>(y) + 0.5f;
                bool hidden = false;
                for (const PixelRect &h : holes) {
                    hidden = hidden || in_rect(h, cx, cy);
                }
                const int n = coverage(pieces, cx, cy);
                ok = n <= 1 && (hidden || n == 1); // never doubled; every pixel not under any hole is still drawn
            }
        }
        check(ok, "a skipped hole leaves no gap and no overlap");
    }

    // A hole sticking out of a bigger one (two pixels past it, as a card past its panel's inset) is a second cut, not a nested one.
    {
        const PixelRect shape{0, 0, 1440, 900};
        std::vector<PixelRect> holes = {PixelRect{48, 706, 672, 886}, PixelRect{20, 94, 1420, 884}};
        std::vector<PixelRect> pieces;
        check(SFT::UI::carve(shape, holes, pieces) && pieces.size() <= 8, "a hole poking out of the largest one stays within budget");
    }

    // Holes inside a bigger hole cost nothing: a window-sized shape under a panel that itself has three cards over it is cut once.
    {
        const PixelRect shape{0, 0, 1440, 900};
        const PixelRect panel{20, 94, 1420, 884};
        std::vector<PixelRect> holes = {PixelRect{48, 234, 672, 437}, PixelRect{48, 470, 672, 680}, PixelRect{48, 706, 672, 880}, panel};
        std::vector<PixelRect> pieces;
        check(SFT::UI::carve(shape, holes, pieces) && pieces.size() == 4, "nested holes collapse into the one that contains them");
        float area = 0.0f;
        for (const PixelRect &p : pieces) {
            area += p.area();
        }
        check(area == 1440.0f * 900.0f - panel.area(), "and the hidden area is exactly the outer hole's");
    }

    // A shape fully covered by one hole disappears.
    {
        const PixelRect shape{5, 5, 20, 20};
        const PixelRect hole{0, 0, 30, 30};
        std::vector<PixelRect> pieces;
        check(SFT::UI::carve(shape, {&hole, 1}, pieces) && pieces.empty(), "a fully hidden shape has no pieces");
    }

    // occluder_hole: inset by radius + margin, clipped to the scissor, on whole pixels, and strictly inside the shape's solid region.
    {
        const PixelRect shape{18.0f, 92.0f, 1422.0f, 886.0f};
        const auto hole = SFT::UI::occluder_hole(shape, 0.0f, PixelRect{18, 92, 1422, 886});
        check(hole && hole->x0 == 20.0f && hole->y0 == 94.0f && hole->x1 == 1420.0f && hole->y1 == 884.0f, "plain rect: inset by the margin only");
        const auto rounded = SFT::UI::occluder_hole(PixelRect{40.0f, 225.4f, 680.0f, 445.4f}, 6.0f, PixelRect{0, 0, 1440, 900});
        check(rounded && rounded->x0 == 48.0f && rounded->y0 == 234.0f && rounded->x1 == 672.0f && rounded->y1 == 437.0f, "radius 6: inset by radius + margin, whole pixels inward");
        check(!SFT::UI::occluder_hole(PixelRect{0, 0, 6, 6}, 3.0f, PixelRect{0, 0, 100, 100}), "a shape too small for its own inset has no hole");
        const auto clipped = SFT::UI::occluder_hole(PixelRect{0, 0, 100, 100}, 0.0f, PixelRect{30, 30, 60, 60});
        check(clipped && clipped->x0 == 30.0f && clipped->x1 == 60.0f, "the scissor bounds the hole");
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("OcclusionTest passed");
    return 0;
}
