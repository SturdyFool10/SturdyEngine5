#include <Audio/AcousticVoxels.hpp>

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace SFT::Audio {

    namespace {
        using Coord = AcousticVoxelGrid::Coord;

        constexpr f32 kInf = std::numeric_limits<f32>::infinity();

        /// Triangle / box overlap (Akenine-Möller): the nine edge-cross axes, the box axes, and the triangle's plane.
        bool triangle_box_overlap(const glm::vec3 &center, const glm::vec3 &half, const glm::vec3 &a, const glm::vec3 &b, const glm::vec3 &c) {
            const glm::vec3 v[3] = {a - center, b - center, c - center};
            const glm::vec3 e[3] = {v[1] - v[0], v[2] - v[1], v[0] - v[2]};
            for (const glm::vec3 &edge : e) {
                for (int axis_index = 0; axis_index < 3; ++axis_index) {
                    glm::vec3 unit(0.0f);
                    unit[axis_index] = 1.0f;
                    const glm::vec3 axis = glm::cross(edge, unit);
                    if (glm::dot(axis, axis) < 1e-20f) continue;
                    const f32 p0 = glm::dot(v[0], axis), p1 = glm::dot(v[1], axis), p2 = glm::dot(v[2], axis);
                    const f32 r = half.x * std::fabs(axis.x) + half.y * std::fabs(axis.y) + half.z * std::fabs(axis.z);
                    if (std::min({p0, p1, p2}) > r || std::max({p0, p1, p2}) < -r) return false;
                }
            }
            for (int i = 0; i < 3; ++i) {
                const f32 low = std::min({v[0][i], v[1][i], v[2][i]}), high = std::max({v[0][i], v[1][i], v[2][i]});
                if (low > half[i] || high < -half[i]) return false;
            }
            const glm::vec3 normal = glm::cross(e[0], e[1]);
            const f32 d = glm::dot(normal, v[0]);
            const f32 r = half.x * std::fabs(normal.x) + half.y * std::fabs(normal.y) + half.z * std::fabs(normal.z);
            return std::fabs(d) <= r;
        }

        /// Ray against a box: the entry distance when the ray enters it from outside within [0, max_distance]; false when it misses, starts
        /// inside, or the box is farther. `face` receives the axis (0..2) of the face entered.
        inline bool enter_box(const glm::vec3 &origin, const glm::vec3 &inverse, const glm::vec3 &low, const glm::vec3 &high, f32 max_distance, f32 &t_enter, int &face) {
            f32 t_near = -kInf, t_far = kInf;
            int near_axis = 0;
            for (int i = 0; i < 3; ++i) {
                const f32 t0 = (low[i] - origin[i]) * inverse[i];
                const f32 t1 = (high[i] - origin[i]) * inverse[i];
                const f32 lo = std::min(t0, t1), hi = std::max(t0, t1);
                if (lo > t_near) {
                    t_near = lo;
                    near_axis = i;
                }
                t_far = std::min(t_far, hi);
            }
            // NaN (0 * inf: the origin on the slab's plane with the ray parallel to it) fails the comparisons and counts as a miss.
            if (!(t_near <= t_far) || !(t_near > 0.0f) || t_near > max_distance) return false;
            t_enter = t_near;
            face = near_axis;
            return true;
        }

        inline glm::vec3 safe_inverse(const glm::vec3 &d) {
            return glm::vec3(d.x != 0.0f ? 1.0f / d.x : kInf, d.y != 0.0f ? 1.0f / d.y : kInf, d.z != 0.0f ? 1.0f / d.z : kInf);
        }

        template <class T>
        void append_bytes(std::vector<std::byte> &out, const T &value) {
            const auto *p = reinterpret_cast<const std::byte *>(&value);
            out.insert(out.end(), p, p + sizeof(T));
        }
        template <class T>
        bool read_bytes(std::span<const std::byte> bytes, usize &at, T &value) {
            if (at + sizeof(T) > bytes.size()) return false;
            std::memcpy(&value, bytes.data() + at, sizeof(T));
            at += sizeof(T);
            return true;
        }
    } // namespace

    // ---- grid ---------------------------------------------------------------------------------------------------------------------

    AcousticVoxelGrid::AcousticVoxelGrid(f32 voxel_size, const glm::vec3 &origin) : size_(voxel_size > 1e-4f ? voxel_size : 0.25f), origin_(origin) {}

    u64 AcousticVoxelGrid::brick_key(const Coord &brick) noexcept {
        constexpr i32 bias = 1 << 20;
        const auto field = [](i32 v) { return static_cast<u64>(v + bias) & 0x1FFFFFu; };
        return field(brick.x) | (field(brick.y) << 21) | (field(brick.z) << 42);
    }

    AcousticVoxelGrid::Coord AcousticVoxelGrid::brick_coord(u64 key) noexcept {
        constexpr i32 bias = 1 << 20;
        return Coord(static_cast<i32>(key & 0x1FFFFFu) - bias, static_cast<i32>((key >> 21) & 0x1FFFFFu) - bias, static_cast<i32>((key >> 42) & 0x1FFFFFu) - bias);
    }

    void AcousticVoxelGrid::set(const Coord &coord, AcousticMaterialId material) {
        const Coord brick = Coord(coord.x >> 3, coord.y >> 3, coord.z >> 3);
        const u32 cell = static_cast<u32>(coord.x & 7) | (static_cast<u32>(coord.y & 7) << 3) | (static_cast<u32>(coord.z & 7) << 6);
        const u64 key = brick_key(brick);
        const u16 stored = material == no_acoustic_material ? u16{0} : static_cast<u16>(std::min<AcousticMaterialId>(material, 0xFFFEu) + 1u);
        auto it = bricks_.find(key);
        if (it == bricks_.end()) {
            if (stored == 0) return;
            it = bricks_.emplace(key, std::make_unique<Brick>()).first;
        }
        Brick &b = *it->second;
        const u16 before = b.cells[cell];
        if (before == stored) return;
        b.cells[cell] = stored;
        if (before == 0) {
            ++b.count;
            ++voxels_;
        } else if (stored == 0) {
            --b.count;
            --voxels_;
        }
        if (b.count == 0) bricks_.erase(it);
    }

    AcousticMaterialId AcousticVoxelGrid::get(const Coord &coord) const noexcept {
        const auto it = bricks_.find(brick_key(Coord(coord.x >> 3, coord.y >> 3, coord.z >> 3)));
        if (it == bricks_.end()) return no_acoustic_material;
        const u32 cell = static_cast<u32>(coord.x & 7) | (static_cast<u32>(coord.y & 7) << 3) | (static_cast<u32>(coord.z & 7) << 6);
        const u16 stored = it->second->cells[cell];
        return stored == 0 ? no_acoustic_material : static_cast<AcousticMaterialId>(stored - 1u);
    }

    void AcousticVoxelGrid::fill_box(const Coord &low, const Coord &high, AcousticMaterialId material) {
        for (i32 z = low.z; z <= high.z; ++z) {
            for (i32 y = low.y; y <= high.y; ++y) {
                for (i32 x = low.x; x <= high.x; ++x) set(Coord(x, y, z), material);
            }
        }
    }

    void AcousticVoxelGrid::clear() {
        bricks_.clear();
        voxels_ = 0;
    }

    bool AcousticVoxelGrid::bounds(Coord &low, Coord &high) const noexcept {
        if (voxels_ == 0) return false;
        low = Coord(std::numeric_limits<i32>::max());
        high = Coord(std::numeric_limits<i32>::min());
        for (const auto &[key, brick] : bricks_) {
            const Coord base = brick_coord(key) * static_cast<int>(brick_size);
            for (u32 i = 0; i < brick_cells; ++i) {
                if (brick->cells[i] == 0) continue;
                const Coord c = base + Coord(i & 7u, (i >> 3) & 7u, i >> 6);
                low = glm::min(low, c);
                high = glm::max(high, c);
            }
        }
        return true;
    }

    bool AcousticVoxelGrid::world_bounds(glm::vec3 &low, glm::vec3 &high) const noexcept {
        Coord a, b;
        if (!bounds(a, b)) return false;
        low = corner_of(a);
        high = corner_of(b + Coord(1));
        return true;
    }

    AcousticVoxelGrid::Coord AcousticVoxelGrid::coord_of(const glm::vec3 &position) const noexcept {
        const glm::vec3 g = (position - origin_) / size_;
        return Coord(static_cast<i32>(std::floor(g.x)), static_cast<i32>(std::floor(g.y)), static_cast<i32>(std::floor(g.z)));
    }

    usize AcousticVoxelGrid::voxelize_triangle(const glm::vec3 &wa, const glm::vec3 &wb, const glm::vec3 &wc, AcousticMaterialId material, Overwrite overwrite) {
        usize added = 0;
        struct Tri {
            glm::vec3 a, b, c;
        };
        std::vector<Tri> stack;
        stack.push_back({(wa - origin_) / size_, (wb - origin_) / size_, (wc - origin_) / size_}); // grid space: voxels are unit cubes
        while (!stack.empty()) {
            const Tri t = stack.back();
            stack.pop_back();
            const glm::vec3 lo = glm::min(glm::min(t.a, t.b), t.c), hi = glm::max(glm::max(t.a, t.b), t.c);
            if (!std::isfinite(lo.x + lo.y + lo.z + hi.x + hi.y + hi.z)) continue;
            const Coord first(static_cast<i32>(std::floor(lo.x)), static_cast<i32>(std::floor(lo.y)), static_cast<i32>(std::floor(lo.z)));
            const Coord last(static_cast<i32>(std::floor(hi.x)), static_cast<i32>(std::floor(hi.y)), static_cast<i32>(std::floor(hi.z)));
            const i64 cells = static_cast<i64>(last.x - first.x + 1) * (last.y - first.y + 1) * (last.z - first.z + 1);
            const glm::vec3 edges[3] = {t.b - t.a, t.c - t.b, t.a - t.c};
            int longest = 0;
            for (int i = 1; i < 3; ++i) {
                if (glm::dot(edges[i], edges[i]) > glm::dot(edges[longest], edges[longest])) longest = i;
            }
            if (cells > 216 && glm::dot(edges[longest], edges[longest]) > 4.0f) {
                // Too many cells to test one by one: split the longest edge and handle the halves.
                const glm::vec3 verts[3] = {t.a, t.b, t.c};
                const glm::vec3 p = verts[longest], q = verts[(longest + 1) % 3], opposite = verts[(longest + 2) % 3];
                const glm::vec3 mid = (p + q) * 0.5f;
                stack.push_back({p, mid, opposite});
                stack.push_back({mid, q, opposite});
                continue;
            }
            // A thin pad keeps triangles that lie exactly on voxel faces (a wall on a grid plane) from being missed by rounding.
            const glm::vec3 half(0.5f + 1e-4f);
            for (i32 z = first.z; z <= last.z; ++z) {
                for (i32 y = first.y; y <= last.y; ++y) {
                    for (i32 x = first.x; x <= last.x; ++x) {
                        const Coord c(x, y, z);
                        if (!triangle_box_overlap(glm::vec3(c) + 0.5f, half, t.a, t.b, t.c)) continue;
                        const AcousticMaterialId existing = get(c);
                        if (existing == material || (existing != no_acoustic_material && overwrite == Overwrite::KeepExisting)) continue;
                        set(c, material);
                        if (existing == no_acoustic_material) ++added;
                    }
                }
            }
        }
        return added;
    }

    usize AcousticVoxelGrid::voxelize_mesh(std::span<const glm::vec3> positions, std::span<const u32> indices, AcousticMaterialId material, const glm::mat4 &transform,
                                           Overwrite overwrite) {
        usize added = 0;
        for (usize i = 0; i + 2 < indices.size(); i += 3) {
            const u32 ia = indices[i], ib = indices[i + 1], ic = indices[i + 2];
            if (ia >= positions.size() || ib >= positions.size() || ic >= positions.size()) continue;
            const glm::vec3 a = glm::vec3(transform * glm::vec4(positions[ia], 1.0f));
            const glm::vec3 b = glm::vec3(transform * glm::vec4(positions[ib], 1.0f));
            const glm::vec3 c = glm::vec3(transform * glm::vec4(positions[ic], 1.0f));
            added += voxelize_triangle(a, b, c, material, overwrite);
        }
        return added;
    }

    std::expected<void, UString> AcousticVoxelGrid::merge(const AcousticVoxelGrid &other, Overwrite overwrite) {
        if (std::fabs(other.size_ - size_) > 1e-6f * size_) return std::unexpected("audio: grids with different voxel sizes cannot be merged");
        const glm::vec3 shift = (other.origin_ - origin_) / size_;
        const glm::vec3 whole = glm::round(shift);
        if (glm::any(glm::greaterThan(glm::abs(shift - whole), glm::vec3(1e-3f)))) return std::unexpected("audio: the grids' origins are not on the same lattice");
        const Coord offset(static_cast<i32>(whole.x), static_cast<i32>(whole.y), static_cast<i32>(whole.z));
        other.for_each([&](const Coord &c, AcousticMaterialId material) {
            const Coord target = c + offset;
            if (overwrite == Overwrite::KeepExisting && solid(target)) return;
            set(target, material);
        });
        return {};
    }

    std::expected<AcousticVoxelGrid, UString> AcousticVoxelGrid::from_dense(const glm::uvec3 &dimensions, f32 voxel_size, const glm::vec3 &origin,
                                                                             std::span<const AcousticMaterialId> cells) {
        const u64 expected = static_cast<u64>(dimensions.x) * dimensions.y * dimensions.z;
        if (voxel_size <= 1e-4f || !std::isfinite(voxel_size)) return std::unexpected("audio: the voxel size must be positive");
        if (expected != cells.size()) return std::unexpected("audio: the voxel array does not match the dimensions");
        AcousticVoxelGrid grid(voxel_size, origin);
        usize at = 0;
        for (u32 z = 0; z < dimensions.z; ++z) {
            for (u32 y = 0; y < dimensions.y; ++y) {
                for (u32 x = 0; x < dimensions.x; ++x, ++at) {
                    if (cells[at] != no_acoustic_material) grid.set(Coord(static_cast<i32>(x), static_cast<i32>(y), static_cast<i32>(z)), cells[at]);
                }
            }
        }
        return grid;
    }

    bool AcousticVoxelGrid::raycast(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance, AudioRayHit &hit) const {
        if (voxels_ == 0) return false;
        const glm::vec3 o = (origin - origin_) / size_;
        const f32 limit = max_distance / size_;
        Coord c(static_cast<i32>(std::floor(o.x)), static_cast<i32>(std::floor(o.y)), static_cast<i32>(std::floor(o.z)));
        glm::ivec3 step(0);
        glm::vec3 delta(kInf), next(kInf);
        for (int i = 0; i < 3; ++i) {
            if (direction[i] > 0.0f) {
                step[i] = 1;
                delta[i] = 1.0f / direction[i];
                next[i] = (static_cast<f32>(c[i] + 1) - o[i]) * delta[i];
            } else if (direction[i] < 0.0f) {
                step[i] = -1;
                delta[i] = -1.0f / direction[i];
                next[i] = (o[i] - static_cast<f32>(c[i])) * delta[i];
            }
        }
        f32 t = 0.0f;
        bool inside = solid(c);
        for (int guard = 0; guard < 1 << 22; ++guard) {
            int axis = 0;
            if (next.y < next.x) axis = 1;
            if (next.z < next[axis]) axis = 2;
            t = next[axis];
            if (!(t <= limit)) return false;
            c[axis] += step[axis];
            next[axis] += delta[axis];
            const AcousticMaterialId material = get(c);
            if (material == no_acoustic_material) {
                inside = false;
                continue;
            }
            if (inside) continue; // still walking out of the solid the ray started in
            hit.distance = t * size_;
            hit.normal = glm::vec3(0.0f);
            hit.normal[axis] = -static_cast<f32>(step[axis]);
            hit.material = material;
            return true;
        }
        return false;
    }

    std::vector<std::byte> AcousticVoxelGrid::serialize() const {
        std::vector<std::byte> out;
        constexpr u32 magic = 0x58565341u; // "ASVX"
        append_bytes(out, magic);
        append_bytes(out, u32{1});
        append_bytes(out, size_);
        append_bytes(out, origin_.x);
        append_bytes(out, origin_.y);
        append_bytes(out, origin_.z);
        append_bytes(out, static_cast<u64>(bricks_.size()));
        for (const auto &[key, brick] : bricks_) {
            const Coord c = brick_coord(key);
            append_bytes(out, c.x);
            append_bytes(out, c.y);
            append_bytes(out, c.z);
            // Runs of equal cells: (count, value) pairs, which flattens walls and empty space to almost nothing.
            u32 at = 0;
            std::vector<std::pair<u16, u16>> runs;
            while (at < brick_cells) {
                u32 end = at + 1;
                while (end < brick_cells && brick->cells[end] == brick->cells[at]) ++end;
                runs.emplace_back(static_cast<u16>(end - at), brick->cells[at]);
                at = end;
            }
            append_bytes(out, static_cast<u16>(runs.size()));
            for (const auto &[length, value] : runs) {
                append_bytes(out, length);
                append_bytes(out, value);
            }
        }
        return out;
    }

    std::expected<AcousticVoxelGrid, UString> AcousticVoxelGrid::deserialize(std::span<const std::byte> bytes) {
        usize at = 0;
        u32 magic = 0, version = 0;
        f32 size = 0.0f;
        glm::vec3 origin;
        u64 brick_count = 0;
        if (!read_bytes(bytes, at, magic) || magic != 0x58565341u) return std::unexpected("audio: not a voxel grid");
        if (!read_bytes(bytes, at, version) || version != 1) return std::unexpected("audio: unsupported voxel grid version");
        if (!read_bytes(bytes, at, size) || !read_bytes(bytes, at, origin.x) || !read_bytes(bytes, at, origin.y) || !read_bytes(bytes, at, origin.z) ||
            !read_bytes(bytes, at, brick_count)) {
            return std::unexpected("audio: the voxel grid is truncated");
        }
        if (!(size > 1e-4f) || !std::isfinite(size) || !std::isfinite(origin.x + origin.y + origin.z)) return std::unexpected("audio: the voxel grid header is invalid");
        if (brick_count > bytes.size()) return std::unexpected("audio: the voxel grid claims more bricks than it has bytes");
        AcousticVoxelGrid grid(size, origin);
        for (u64 b = 0; b < brick_count; ++b) {
            Coord c;
            u16 run_count = 0;
            if (!read_bytes(bytes, at, c.x) || !read_bytes(bytes, at, c.y) || !read_bytes(bytes, at, c.z) || !read_bytes(bytes, at, run_count)) {
                return std::unexpected("audio: the voxel grid is truncated");
            }
            if (std::abs(c.x) >= (1 << 20) || std::abs(c.y) >= (1 << 20) || std::abs(c.z) >= (1 << 20)) return std::unexpected("audio: the voxel grid has an invalid brick");
            u32 cell = 0;
            for (u16 r = 0; r < run_count; ++r) {
                u16 length = 0, value = 0;
                if (!read_bytes(bytes, at, length) || !read_bytes(bytes, at, value)) return std::unexpected("audio: the voxel grid is truncated");
                if (length == 0 || cell + length > brick_cells) return std::unexpected("audio: a voxel run does not fit its brick");
                if (value != 0) {
                    for (u32 k = 0; k < length; ++k, ++cell) {
                        const u32 i = cell;
                        grid.set(c * static_cast<int>(brick_size) + Coord(i & 7u, (i >> 3) & 7u, i >> 6), static_cast<AcousticMaterialId>(value - 1u));
                    }
                } else {
                    cell += length;
                }
            }
            if (cell != brick_cells) return std::unexpected("audio: a voxel brick is incomplete");
        }
        return grid;
    }

    // ---- bounding-volume hierarchy over merged boxes -----------------------------------------------------------------------------

    std::shared_ptr<VoxelBvh> VoxelBvh::build(const AcousticVoxelGrid &grid, const VoxelBvhSettings &settings) {
        auto bvh = std::shared_ptr<VoxelBvh>(new VoxelBvh());
        bvh->voxel_count_ = grid.voxel_count();
        const f32 size = grid.voxel_size();
        if (settings.merge_voxels) {
            // Greedy meshing of the voxels into boxes: grow a run along x, then widen it along y, then deepen it along z, while every cell
            // is the same material and not yet taken.
            std::unordered_map<u64, AcousticMaterialId> cells;
            cells.reserve(grid.voxel_count() * 2);
            std::vector<Coord> order;
            order.reserve(grid.voxel_count());
            const auto pack = [](const Coord &c) {
                constexpr i32 bias = 1 << 20;
                return (static_cast<u64>(c.x + bias) & 0x1FFFFFu) | ((static_cast<u64>(c.y + bias) & 0x1FFFFFu) << 21) | ((static_cast<u64>(c.z + bias) & 0x1FFFFFu) << 42);
            };
            grid.for_each([&](const Coord &c, AcousticMaterialId m) {
                cells.emplace(pack(c), m);
                order.push_back(c);
            });
            std::sort(order.begin(), order.end(), [](const Coord &a, const Coord &b) { return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x); });
            std::unordered_map<u64, bool> taken;
            taken.reserve(order.size() * 2);
            const auto free_cell = [&](const Coord &c, AcousticMaterialId m) {
                const auto it = cells.find(pack(c));
                return it != cells.end() && it->second == m && !taken.contains(pack(c));
            };
            for (const Coord &start : order) {
                if (taken.contains(pack(start))) continue;
                const AcousticMaterialId m = cells[pack(start)];
                Coord end = start;
                while (free_cell(Coord(end.x + 1, end.y, end.z), m)) ++end.x;
                const auto row_free = [&](i32 y, i32 z) {
                    for (i32 x = start.x; x <= end.x; ++x) {
                        if (!free_cell(Coord(x, y, z), m)) return false;
                    }
                    return true;
                };
                while (row_free(end.y + 1, start.z)) ++end.y;
                const auto plane_free = [&](i32 z) {
                    for (i32 y = start.y; y <= end.y; ++y) {
                        for (i32 x = start.x; x <= end.x; ++x) {
                            if (!free_cell(Coord(x, y, z), m)) return false;
                        }
                    }
                    return true;
                };
                while (plane_free(end.z + 1)) ++end.z;
                for (i32 z = start.z; z <= end.z; ++z) {
                    for (i32 y = start.y; y <= end.y; ++y) {
                        for (i32 x = start.x; x <= end.x; ++x) taken.emplace(pack(Coord(x, y, z)), true);
                    }
                }
                bvh->boxes_.push_back({grid.corner_of(start), grid.corner_of(end + Coord(1)), m});
            }
        } else {
            grid.for_each([&](const Coord &c, AcousticMaterialId m) { bvh->boxes_.push_back({grid.corner_of(c), grid.corner_of(c + Coord(1)), m}); });
        }
        (void)size;
        if (!bvh->boxes_.empty()) {
            bvh->nodes_.reserve(bvh->boxes_.size() * 2 / std::max(settings.max_leaf_boxes, 1u) + 8);
            bvh->nodes_.emplace_back();
            bvh->fill_node(0, 0, static_cast<u32>(bvh->boxes_.size()), std::max(settings.max_leaf_boxes, 1u));
        }
        return bvh;
    }

    void VoxelBvh::fill_node(u32 index, u32 first, u32 count, u32 max_leaf) {
        glm::vec3 low(kInf), high(-kInf), centroid_low(kInf), centroid_high(-kInf);
        for (u32 i = first; i < first + count; ++i) {
            low = glm::min(low, boxes_[i].min);
            high = glm::max(high, boxes_[i].max);
            const glm::vec3 c = (boxes_[i].min + boxes_[i].max) * 0.5f;
            centroid_low = glm::min(centroid_low, c);
            centroid_high = glm::max(centroid_high, c);
        }
        nodes_[index].min = low;
        nodes_[index].max = high;
        const glm::vec3 spread = centroid_high - centroid_low;
        if (count <= max_leaf || (spread.x <= 0.0f && spread.y <= 0.0f && spread.z <= 0.0f)) {
            nodes_[index].left_or_first = first;
            nodes_[index].count = count;
            return;
        }
        const int axis = spread.x >= spread.y && spread.x >= spread.z ? 0 : (spread.y >= spread.z ? 1 : 2);
        const u32 mid = first + count / 2;
        std::nth_element(boxes_.begin() + first, boxes_.begin() + mid, boxes_.begin() + first + count, [axis](const Box &a, const Box &b) {
            return a.min[axis] + a.max[axis] < b.min[axis] + b.max[axis];
        });
        const u32 left = static_cast<u32>(nodes_.size());
        nodes_.emplace_back();
        nodes_.emplace_back();
        nodes_[index].left_or_first = left;
        nodes_[index].count = 0;
        fill_node(left, first, mid - first, max_leaf);
        fill_node(left + 1, mid, first + count - mid, max_leaf);
    }

    bool VoxelBvh::bounds(glm::vec3 &low, glm::vec3 &high) const noexcept {
        if (nodes_.empty()) return false;
        low = nodes_[0].min;
        high = nodes_[0].max;
        return true;
    }

    template <bool AnyHit>
    bool VoxelBvh::traverse(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance, AudioRayHit *hit) const {
        if (nodes_.empty()) return false;
        const glm::vec3 inverse = safe_inverse(direction);
        f32 best = max_distance;
        bool found = false;
        int best_face = 0;
        AcousticMaterialId best_material = no_acoustic_material;
        u32 stack[64];
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const Node &node = nodes_[stack[--top]];
            // A node's bounds are entered or contain the origin; either way the box inside can still be hit, so test with "inside counts".
            f32 t_near = 0.0f, t_far = best;
            for (int i = 0; i < 3; ++i) {
                const f32 t0 = (node.min[i] - origin[i]) * inverse[i], t1 = (node.max[i] - origin[i]) * inverse[i];
                t_near = std::max(t_near, std::min(t0, t1));
                t_far = std::min(t_far, std::max(t0, t1));
            }
            if (!(t_near <= t_far)) continue;
            if (node.count > 0) {
                for (u32 i = node.left_or_first; i < node.left_or_first + node.count; ++i) {
                    const Box &box = boxes_[i];
                    f32 t;
                    int face;
                    if (enter_box(origin, inverse, box.min, box.max, best, t, face)) {
                        if constexpr (AnyHit) return true;
                        best = t;
                        best_face = face;
                        best_material = box.material;
                        found = true;
                    }
                }
            } else if (top + 2 <= 64) {
                stack[top++] = node.left_or_first;
                stack[top++] = node.left_or_first + 1;
            }
        }
        if constexpr (!AnyHit) {
            if (found && hit != nullptr) {
                hit->distance = best;
                hit->normal = glm::vec3(0.0f);
                hit->normal[best_face] = direction[best_face] > 0.0f ? -1.0f : 1.0f;
                hit->material = best_material;
            }
        }
        return found;
    }

    bool VoxelBvh::closest_hit(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance, AudioRayHit &hit) const {
        return traverse<false>(origin, direction, max_distance, &hit);
    }

    bool VoxelBvh::any_hit(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance) const {
        return traverse<true>(origin, direction, max_distance, nullptr);
    }

} // namespace SFT::Audio
