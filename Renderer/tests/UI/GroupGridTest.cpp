// UiGroupGrid: the blocked "latest group per cell" grid must give exactly the answers of a flat grid for any sequence of rectangle
// raises and queries, across frames, for sizes that are not multiples of the block size.

#include <Renderer/UI/UiGroupGrid.hpp>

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

    struct FlatGrid {
        int columns = 1, rows = 1;
        std::vector<int> cells;
        void reset(int c, int r) {
            columns = c;
            rows = r;
            cells.assign(static_cast<size_t>(c) * static_cast<size_t>(r), -1);
        }
        int query(int x0, int y0, int x1, int y1) const {
            int m = -1;
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x)
                    m = std::max(m, cells[static_cast<size_t>(y) * static_cast<size_t>(columns) + static_cast<size_t>(x)]);
            return m;
        }
        void raise(int x0, int y0, int x1, int y1, int v) {
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    int &c = cells[static_cast<size_t>(y) * static_cast<size_t>(columns) + static_cast<size_t>(x)];
                    c = std::max(c, v);
                }
        }
    };
} // namespace

int main() {
    using SFT::UI::GroupGrid;
    std::mt19937 rng{12345};

    const int sizes[][2] = {{1, 1}, {7, 9}, {8, 8}, {9, 17}, {64, 40}, {180, 113}};
    for (const int max_value : {1000, 1000000}) { // narrow (16-bit) and wide (32-bit) cells
    for (const auto &size : sizes) {
        GroupGrid grid;
        FlatGrid flat;
        for (int frame = 0; frame < 40; ++frame) {
            grid.reset(size[0], size[1], max_value);
            flat.reset(size[0], size[1]);
            int group = 0;
            for (int op = 0; op < 300; ++op) {
                const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
                // A mix of tiny, medium, whole-surface and block-aligned rectangles.
                int x0 = pick(size[0]), x1 = pick(size[0]), y0 = pick(size[1]), y1 = pick(size[1]);
                switch (pick(4)) {
                    case 0: x1 = x0; y1 = y0; break;
                    case 1: x0 = 0; y0 = 0; x1 = size[0] - 1; y1 = size[1] - 1; break;
                    case 2: x0 = x0 / 8 * 8; y0 = y0 / 8 * 8; x1 = std::min(size[0] - 1, x1 / 8 * 8 + 7); y1 = std::min(size[1] - 1, y1 / 8 * 8 + 7); break;
                    default: break;
                }
                if (x0 > x1) std::swap(x0, x1);
                if (y0 > y1) std::swap(y0, y1);
                const int q_grid = grid.query(x0, y0, x1, y1);
                const int q_flat = flat.query(x0, y0, x1, y1);
                if (q_grid != q_flat) {
                    std::fprintf(stderr, "mismatch %dx%d frame %d op %d: grid=%d flat=%d\n", size[0], size[1], frame, op, q_grid, q_flat);
                }
                check(q_grid == q_flat, "query agrees with the flat grid");
                if (pick(3) != 0) {
                    ++group;
                    grid.raise(x0, y0, x1, y1, group);
                    flat.raise(x0, y0, x1, y1, group);
                }
            }
        }
    }
    }

    // A stale frame's writes must not leak into the next frame.
    {
        GroupGrid grid;
        grid.reset(40, 40, 100);
        grid.raise(3, 3, 5, 5, 9);
        grid.raise(0, 0, 39, 39, 4);
        grid.reset(40, 40, 100);
        check(grid.query(0, 0, 39, 39) == -1, "a new frame starts empty");
        grid.raise(10, 10, 10, 10, 2);
        check(grid.query(3, 3, 5, 5) == -1, "cells of an earlier frame stay cleared");
        check(grid.query(10, 10, 10, 10) == 2, "a partial raise is visible to a cell query");
        check(grid.query(8, 8, 15, 15) == 2, "and to a whole-block query");
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("GroupGridTest passed");
    return 0;
}
