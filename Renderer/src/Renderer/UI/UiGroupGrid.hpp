#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace SFT::UI {

    /// "Latest group that touched this cell" over a grid of surface cells, with range raise and range max queries.
    ///
    /// The UI renderer's draw-reordering pass asks, for every paint entry, for the largest group id already placed anywhere under the
    /// entry's rectangle, then raises that rectangle to the entry's own group. A flat grid makes both operations cost one visit per cell, so
    /// a window-sized background quad costs every cell of the surface twice per frame (about 40,000 visits for 1440x900 at 8 px cells).
    ///
    /// This grid keeps the flat cells but groups them into 8x8 blocks. A rectangle covering a whole block touches the block's two summary
    /// values instead of its 64 cells; only the blocks a rectangle's border cuts through are visited cell by cell. Results are identical
    /// to the flat grid for any sequence of operations (checked against a flat reference in `UiGroupGridTest`).
    ///
    /// Cells are 16-bit when the caller promises no value above 32766 (the baseline x86-64 target has no 32-bit integer max instruction, but
    /// has a 16-bit one with twice the lanes, so the scans run several times faster), and 32-bit otherwise.
    ///
    /// Cells of a block are cleared lazily, the first time the block is partly written in a frame, so starting a frame costs one pass over
    /// the (few hundred) blocks, never the cells.
    class GroupGrid {
      public:
        static constexpr i32 block = 8;

        /// Starts a frame: every cell reads as -1. Reuses the allocation when the size is unchanged. `max_value` is the largest value that will
        /// be raised into the grid this frame.
        void reset(i32 columns, i32 rows, i32 max_value = std::numeric_limits<i32>::max()) {
            wide_ = max_value > std::numeric_limits<i16>::max() - 1;
            columns_ = std::max<i32>(1, columns);
            rows_ = std::max<i32>(1, rows);
            block_columns_ = (columns_ + block - 1) / block;
            block_rows_ = (rows_ + block - 1) / block;
            const usize blocks = static_cast<usize>(block_columns_) * static_cast<usize>(block_rows_);
            const usize cells = static_cast<usize>(columns_) * static_cast<usize>(rows_);
            const usize live_cells = wide_ ? cells32_.size() : cells16_.size();
            if (tag_.size() != blocks || live_cells != cells) {
                tag_.assign(blocks, -1);
                fine_max_.assign(blocks, -1);
                stamp_.assign(blocks, 0);
                if (wide_) {
                    cells32_.assign(cells, -1);
                    cells16_.clear();
                } else {
                    cells16_.assign(cells, -1);
                    cells32_.clear();
                }
                epoch_ = 1;
                return;
            }
            std::ranges::fill(tag_, -1);
            std::ranges::fill(fine_max_, -1);
            if (++epoch_ == 0) { // the stamp counter wrapped: forget every old stamp
                std::ranges::fill(stamp_, 0);
                epoch_ = 1;
            }
        }

        /// Largest value under the inclusive cell rectangle [x0,x1] x [y0,y1] (already clamped to the grid), or -1.
        ///
        /// Works one block row at a time. A block row the rectangle covers top to bottom uses the summary values of the blocks it covers
        /// across, and cell scans only for its (at most two) side blocks. A block row the rectangle only cuts through (a text line, a table
        /// row, a thin bar: the common shapes) is scanned as whole cell rows across all the blocks at once, so there is no per-block
        /// bookkeeping for the several blocks such a rectangle spans.
        [[nodiscard]] i32 query(i32 x0, i32 y0, i32 x1, i32 y1) const {
            i32 result = -1;
            const i32 bx0 = x0 / block;
            const i32 bx1 = x1 / block;
            for (i32 by = y0 / block; by <= y1 / block; ++by) {
                const usize base = static_cast<usize>(by) * static_cast<usize>(block_columns_);
                const i32 band_bottom = std::min(by * block + block, rows_) - 1;
                const i32 row_lo = std::max(y0, by * block);
                const i32 row_hi = std::min(y1, band_bottom);
                for (i32 bx = bx0; bx <= bx1; ++bx) {
                    result = std::max(result, tag_[base + static_cast<usize>(bx)]);
                }
                if (row_lo == by * block && row_hi == band_bottom) {
                    for (i32 bx = bx0; bx <= bx1; ++bx) {
                        const usize b = base + static_cast<usize>(bx);
                        const i32 left = bx * block;
                        const i32 right = std::min(left + block, columns_) - 1;
                        if (x0 <= left && x1 >= right) {
                            result = std::max(result, fine_max_[b]);
                        } else if (stamp_[b] == epoch_) {
                            const Overlap o{std::max(x0, left), row_lo, std::min(x1, right), row_hi, false};
                            result = std::max(result, wide_ ? scan_max(cells32_.data(), o) : scan_max(cells16_.data(), o));
                        }
                    }
                    continue;
                }
                // Partial band: scan each maximal run of blocks written this frame as contiguous cell rows (the rest read as -1).
                i32 bx = bx0;
                while (bx <= bx1) {
                    if (stamp_[base + static_cast<usize>(bx)] != epoch_) {
                        ++bx;
                        continue;
                    }
                    i32 run_end = bx;
                    while (run_end < bx1 && stamp_[base + static_cast<usize>(run_end) + 1] == epoch_) {
                        ++run_end;
                    }
                    const Overlap o{std::max(x0, bx * block), row_lo, std::min(x1, std::min(run_end * block + block, columns_) - 1), row_hi,
                                    false};
                    result = std::max(result, wide_ ? scan_max(cells32_.data(), o) : scan_max(cells16_.data(), o));
                    bx = run_end + 1;
                }
            }
            return result;
        }

        /// Raises every cell under the inclusive cell rectangle to at least `value`. Walks block rows the same way `query` does.
        void raise(i32 x0, i32 y0, i32 x1, i32 y1, i32 value) {
            const i32 bx0 = x0 / block;
            const i32 bx1 = x1 / block;
            for (i32 by = y0 / block; by <= y1 / block; ++by) {
                const usize base = static_cast<usize>(by) * static_cast<usize>(block_columns_);
                const i32 band_bottom = std::min(by * block + block, rows_) - 1;
                const i32 row_lo = std::max(y0, by * block);
                const i32 row_hi = std::min(y1, band_bottom);
                if (row_lo == by * block && row_hi == band_bottom) {
                    for (i32 bx = bx0; bx <= bx1; ++bx) {
                        const usize b = base + static_cast<usize>(bx);
                        const i32 left = bx * block;
                        const i32 right = std::min(left + block, columns_) - 1;
                        if (x0 <= left && x1 >= right) {
                            tag_[b] = std::max(tag_[b], value);
                            continue;
                        }
                        touch_block(bx, by, b, value);
                        const Overlap o{std::max(x0, left), row_lo, std::min(x1, right), row_hi, false};
                        scan_raise_any(o, value);
                    }
                    continue;
                }
                for (i32 bx = bx0; bx <= bx1; ++bx) {
                    touch_block(bx, by, base + static_cast<usize>(bx), value);
                }
                scan_raise_any(Overlap{x0, row_lo, x1, row_hi, false}, value);
            }
        }

      private:
        struct Overlap {
            i32 x0, y0, x1, y1;
            bool whole; // the rectangle covers every cell of this block that exists
        };

        [[nodiscard]] Overlap overlap(i32 bx, i32 by, i32 x0, i32 y0, i32 x1, i32 y1) const noexcept {
            const i32 bx0 = bx * block;
            const i32 by0 = by * block;
            const i32 bx1 = std::min(bx0 + block, columns_) - 1;
            const i32 by1 = std::min(by0 + block, rows_) - 1;
            Overlap o{std::max(x0, bx0), std::max(y0, by0), std::min(x1, bx1), std::min(y1, by1), false};
            o.whole = o.x0 == bx0 && o.y0 == by0 && o.x1 == bx1 && o.y1 == by1;
            return o;
        }

        /// Marks block `b` (at block coordinates bx, by) as partly written this frame: clears its cells the first time, and folds `value` into
        /// its summary.
        void touch_block(i32 bx, i32 by, usize b, i32 value) {
            if (stamp_[b] != epoch_) {
                clear_block(bx, by);
                stamp_[b] = epoch_;
            }
            fine_max_[b] = std::max(fine_max_[b], value);
        }

        void scan_raise_any(const Overlap &o, i32 value) noexcept {
            if (wide_) {
                scan_raise(cells32_.data(), o, value);
            } else {
                scan_raise(cells16_.data(), o, static_cast<i16>(value));
            }
        }

        template <typename Cell>
        [[nodiscard]] i32 scan_max(const Cell *cells, const Overlap &o) const noexcept {
            Cell best = -1;
            for (i32 y = o.y0; y <= o.y1; ++y) {
                const Cell *row = cells + static_cast<usize>(y) * static_cast<usize>(columns_);
                for (i32 x = o.x0; x <= o.x1; ++x) {
                    best = std::max(best, row[x]);
                }
            }
            return static_cast<i32>(best);
        }

        template <typename Cell>
        void scan_raise(Cell *cells, const Overlap &o, Cell value) noexcept {
            for (i32 y = o.y0; y <= o.y1; ++y) {
                Cell *row = cells + static_cast<usize>(y) * static_cast<usize>(columns_);
                for (i32 x = o.x0; x <= o.x1; ++x) {
                    row[x] = std::max(row[x], value);
                }
            }
        }

        template <typename Cell>
        void clear_cells(std::vector<Cell> &cells, i32 bx, i32 by) {
            const i32 x0 = bx * block;
            const i32 x1 = std::min(x0 + block, columns_);
            const i32 y1 = std::min(by * block + block, rows_);
            for (i32 y = by * block; y < y1; ++y) {
                std::fill(cells.begin() + static_cast<std::ptrdiff_t>(y) * columns_ + x0,
                          cells.begin() + static_cast<std::ptrdiff_t>(y) * columns_ + x1, Cell{-1});
            }
        }

        void clear_block(i32 bx, i32 by) {
            if (wide_) {
                clear_cells(cells32_, bx, by);
            } else {
                clear_cells(cells16_, bx, by);
            }
        }

        i32 columns_ = 1;
        i32 rows_ = 1;
        i32 block_columns_ = 1;
        i32 block_rows_ = 1;
        u32 epoch_ = 1;
        std::vector<i32> tag_;      // per block: raised across the whole block
        std::vector<i32> fine_max_; // per block: largest value written by a partial raise
        std::vector<u32> stamp_;    // per block: epoch in which its cells were last cleared (older = all -1)
        bool wide_ = true;
        std::vector<i16> cells16_;  // per cell (narrow mode), valid only in blocks stamped with the current epoch
        std::vector<i32> cells32_;  // per cell (wide mode), same
    };

} // namespace SFT::UI
