#pragma once

#include <Audio/Acoustics.hpp>

#include <Foundation/Foundation.hpp>

#include <glm/vec3.hpp>
#include <glm/mat4x4.hpp>

#include <expected>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

/// The acoustic scene as voxels. Instead of handing the audio engine the level's triangles, the application (or a tool at bake time) passes
/// in a voxelized version of it: a grid of cubes, each empty or holding one acoustic material. The grid is built either from meshes
/// (`voxelize_mesh`, conservative: every cube a triangle touches is filled) or from voxels the application already has (`set`, `from_dense`),
/// can be saved with the level (`serialize`), and is turned into a bounding-volume hierarchy of merged boxes (`VoxelBvh`) that answers the ray
/// queries every acoustic effect asks. The cost of tracing now depends on the voxel size you choose, not on how finely the art is modelled.
///
///     AcousticVoxelGrid grid(0.25f);                            // 25 cm cubes
///     grid.voxelize_mesh(wall_positions, wall_indices, concrete);
///     grid.voxelize_mesh(floor_positions, floor_indices, carpet, floor_transform);
///     auto scene = VoxelBvh::build(grid);                       // an AudioRayScene
///     RaycastAcoustics acoustics(scene, materials);
///
/// Voxels are cubes of `voxel_size` meters with their lowest corner at `origin + coordinate * voxel_size`. Hits report the face of the cube the
/// ray entered, so normals are axis-aligned; surfaces that are not (a dome, a ramp) reflect as the staircase they were voxelized to, which is
/// what the `scattering` of a material is for.
namespace SFT::Audio {

    class AcousticVoxelGrid {
      public:
        using Coord = glm::ivec3;

        /// What happens when a mesh covers a voxel that already holds something.
        enum class Overwrite : u8 {
            Replace,      ///< the newest material wins
            KeepExisting, ///< the first material wins (voxelize the important surfaces first)
        };

        explicit AcousticVoxelGrid(f32 voxel_size = 0.25f, const glm::vec3 &origin = glm::vec3(0.0f));

        [[nodiscard]] f32 voxel_size() const noexcept { return size_; }
        [[nodiscard]] const glm::vec3 &origin() const noexcept { return origin_; }

        // ---- the voxels ----------------------------------------------------------------------------------------------
        /// Puts `material` in a voxel (`no_acoustic_material` empties it). The grid is unbounded and sparse.
        void set(const Coord &coord, AcousticMaterialId material);
        [[nodiscard]] AcousticMaterialId get(const Coord &coord) const noexcept;
        [[nodiscard]] bool solid(const Coord &coord) const noexcept { return get(coord) != no_acoustic_material; }
        /// Fills the voxels of the box between two corners (inclusive).
        void fill_box(const Coord &low, const Coord &high, AcousticMaterialId material);
        void clear();

        [[nodiscard]] usize voxel_count() const noexcept { return voxels_; }
        [[nodiscard]] bool empty() const noexcept { return voxels_ == 0; }
        /// The smallest box of coordinates holding every voxel (`high` is inclusive); false when the grid is empty.
        [[nodiscard]] bool bounds(Coord &low, Coord &high) const noexcept;
        /// The same in meters.
        [[nodiscard]] bool world_bounds(glm::vec3 &low, glm::vec3 &high) const noexcept;

        [[nodiscard]] Coord coord_of(const glm::vec3 &position) const noexcept;
        [[nodiscard]] glm::vec3 corner_of(const Coord &coord) const noexcept { return origin_ + glm::vec3(coord) * size_; }
        [[nodiscard]] glm::vec3 center_of(const Coord &coord) const noexcept { return origin_ + (glm::vec3(coord) + 0.5f) * size_; }

        /// Calls `visit(coord, material)` for every voxel (unspecified order).
        template <class Visit>
        void for_each(Visit &&visit) const {
            for (const auto &[key, brick] : bricks_) {
                const Coord base = brick_coord(key) * static_cast<int>(brick_size);
                for (u32 i = 0; i < brick_cells; ++i) {
                    if (brick->cells[i] != 0) {
                        visit(base + Coord(i & 7u, (i >> 3) & 7u, i >> 6), static_cast<AcousticMaterialId>(brick->cells[i] - 1u));
                    }
                }
            }
        }

        // ---- building from geometry ----------------------------------------------------------------------------------
        /// Voxelizes a triangle mesh (positions and triangle indices, transformed by `transform`) with one material: every voxel any
        /// triangle touches is filled. Large triangles are subdivided, so a stadium floor costs what its area costs. Returns the number
        /// of voxels newly set.
        usize voxelize_mesh(std::span<const glm::vec3> positions, std::span<const u32> indices, AcousticMaterialId material,
                            const glm::mat4 &transform = glm::mat4(1.0f), Overwrite overwrite = Overwrite::Replace);
        /// Voxelizes one triangle (world space).
        usize voxelize_triangle(const glm::vec3 &a, const glm::vec3 &b, const glm::vec3 &c, AcousticMaterialId material,
                                Overwrite overwrite = Overwrite::Replace);
        /// Copies another grid's voxels in (it must share this grid's voxel size and have its origin on this grid's lattice).
        [[nodiscard]] std::expected<void, UString> merge(const AcousticVoxelGrid &other, Overwrite overwrite = Overwrite::Replace);

        /// A grid from voxels the application already has: `cells` holds `dimensions.x * dimensions.y * dimensions.z` materials with x
        /// varying fastest (`no_acoustic_material` for empty), the first cell at `origin`.
        [[nodiscard]] static std::expected<AcousticVoxelGrid, UString> from_dense(const glm::uvec3 &dimensions, f32 voxel_size, const glm::vec3 &origin,
                                                                                  std::span<const AcousticMaterialId> cells);

        // ---- queries -------------------------------------------------------------------------------------------------
        /// Nearest solid voxel entered along `direction` (unit) within `max_distance`, found by walking the grid cell by cell. A ray that
        /// starts inside solid voxels first walks out of them. For many queries build a `VoxelBvh`; this is for one-off and tool use.
        [[nodiscard]] bool raycast(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance, AudioRayHit &hit) const;

        // ---- saving --------------------------------------------------------------------------------------------------
        [[nodiscard]] std::vector<std::byte> serialize() const;
        [[nodiscard]] static std::expected<AcousticVoxelGrid, UString> deserialize(std::span<const std::byte> bytes);

      private:
        static constexpr u32 brick_size = 8;
        static constexpr u32 brick_cells = brick_size * brick_size * brick_size;
        struct Brick {
            std::array<u16, brick_cells> cells{}; // material id + 1, 0 = empty
            u32 count = 0;
        };

        [[nodiscard]] static u64 brick_key(const Coord &brick) noexcept;
        [[nodiscard]] static Coord brick_coord(u64 key) noexcept;

        f32 size_;
        glm::vec3 origin_;
        usize voxels_ = 0;
        std::unordered_map<u64, std::unique_ptr<Brick>> bricks_;
    };

    struct VoxelBvhSettings {
        /// Boxes per leaf (more: a shallower tree, more box tests per leaf).
        u32 max_leaf_boxes = 4;
        /// Merge neighbouring voxels of one material into boxes before building (a wall of a thousand voxels becomes a handful of boxes).
        bool merge_voxels = true;
    };

    /// A bounding-volume hierarchy over the voxels of an `AcousticVoxelGrid`, merged into as few axis-aligned boxes as possible. Immutable once
    /// built, safe to query from any thread. A ray reports the first box it enters (its entry face is the hit normal); a ray that starts inside a
    /// box passes out of it first, so stepping a ray through a wall counts each box once however many voxels thick it is.
    class VoxelBvh final : public AudioRayScene {
      public:
        [[nodiscard]] static std::shared_ptr<VoxelBvh> build(const AcousticVoxelGrid &grid, const VoxelBvhSettings &settings = {});

        [[nodiscard]] bool closest_hit(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance, AudioRayHit &hit) const override;
        [[nodiscard]] bool any_hit(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance) const override;

        [[nodiscard]] usize box_count() const noexcept { return boxes_.size(); }
        [[nodiscard]] usize node_count() const noexcept { return nodes_.size(); }
        [[nodiscard]] usize voxel_count() const noexcept { return voxel_count_; }
        /// The world-space box holding everything (false when empty).
        [[nodiscard]] bool bounds(glm::vec3 &low, glm::vec3 &high) const noexcept;

      private:
        struct Box {
            glm::vec3 min, max;
            AcousticMaterialId material;
        };
        struct Node {
            glm::vec3 min{0.0f}, max{0.0f};
            u32 left_or_first = 0; // interior: index of the left child (right = left + 1); leaf: first box slot
            u32 count = 0;         // 0 for interior nodes
        };
        template <bool AnyHit>
        [[nodiscard]] bool traverse(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance, AudioRayHit *hit) const;
        void fill_node(u32 index, u32 first, u32 count, u32 max_leaf);

        std::vector<Box> boxes_;
        std::vector<Node> nodes_;
        usize voxel_count_ = 0;
    };

} // namespace SFT::Audio
