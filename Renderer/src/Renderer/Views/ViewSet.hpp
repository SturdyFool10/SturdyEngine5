#pragma once

// The views of a frame: one for a window, two for a headset (one per eye), up to four for a quad-view headset.
//
// This is the engine's single answer to "how many views is this frame, and what are they", kept apart from any pass so every pass reads it the same way and no
// pass has to know about stereo. A pass is in one of three relations to it (`ViewMode` in `Views/ViewMode.hpp`):
//   * shared      -- runs once and does not care (shadow maps, culling lists, simulation);
//   * multiview   -- runs once with `view_mask` = `ViewSet::view_mask()`, the GPU repeating its draws into layer i for view i (`VK_KHR_multiview`: scene geometry);
//   * per view    -- runs once per view on the single-layer view of layer i with view i's data (screen-space effects, so their shaders stay 2D).
// `ViewSet` is pure data and maths: no GPU, no graphics API, tested without a device. `Shaders/sturdy_views.slang` reads what `gpu_block()` packs.

#include <Foundation/Foundation.hpp>

#include <glm/glm.hpp>

#include <expected>
#include <span>
#include <string>

namespace SFT::Renderer {

    /// The most views one frame can have (a quad-view headset such as the Varjo uses 4).
    inline constexpr u32 max_views = 4;

    /// One view as the application describes it: where it looks from, how it projects, and where it was last frame.
    struct ViewDesc {
        glm::mat4 view{1.0f};
        glm::mat4 projection{1.0f};
        /// This view's view-projection last frame (the temporal history: motion vectors, TAA, reprojection). Defaults to the current one.
        glm::mat4 previous_view_projection{1.0f};
        bool has_previous = false;
        f32 near_plane = 0.01f;
        f32 far_plane = 1000.0f;
    };

    /// What the shaders see of one view (`SturdyViewData` in `Shaders/sturdy_views.slang`). std140-compatible: 5 matrices and 2 vectors, no padding surprises.
    struct ViewGpuData {
        glm::mat4 view{1.0f};
        glm::mat4 projection{1.0f};
        glm::mat4 view_projection{1.0f};
        glm::mat4 inverse_view_projection{1.0f};
        glm::mat4 previous_view_projection{1.0f};
        /// xyz = world-space position of the view, w = near plane.
        glm::vec4 position_near{0.0f};
        /// x = far plane, y = the view's index, zw unused.
        glm::vec4 far_index{0.0f};
    };
    static_assert(sizeof(ViewGpuData) == 5 * 64 + 2 * 16, "ViewGpuData must stay in step with SturdyViewData");

    /// The uniform block (`SturdyViewBlock`): the count, then `max_views` views.
    struct ViewGpuBlock {
        u32 count = 1;
        u32 reserved[3]{};
        ViewGpuData views[max_views]{};
    };
    static_assert(sizeof(ViewGpuBlock) == 16 + max_views * sizeof(ViewGpuData), "ViewGpuBlock must stay in step with SturdyViewBlock");

    enum class ViewSetError : u8 {
        /// No views, or more than `max_views`.
        BadCount,
        /// A matrix holds NaN or infinity, or the projection is singular.
        BadMatrix,
    };

    class ViewSet {
      public:
        /// A frame with one view (every ordinary window).
        [[nodiscard]] static ViewSet single(const ViewDesc &view);

        /// A frame with 1..`max_views` views. Refuses an empty or oversized list and views whose matrices are not finite.
        [[nodiscard]] static std::expected<ViewSet, ViewSetError> create(std::span<const ViewDesc> views);

        [[nodiscard]] u32 count() const noexcept { return count_; }
        [[nodiscard]] bool is_multi_view() const noexcept { return count_ > 1; }
        /// Bit i set for every view i: the `view_mask` a multiview pass takes.
        [[nodiscard]] u32 view_mask() const noexcept { return count_ >= 32 ? ~0u : (1u << count_) - 1u; }
        [[nodiscard]] const ViewDesc &view(u32 index) const noexcept { return views_[index < count_ ? index : 0]; }

        /// The block a shader reads: the views packed in order. `previous_view_projection` falls back to the current one for a view that has no history.
        [[nodiscard]] ViewGpuBlock gpu_block() const noexcept;

        /// The block for a pass that runs once per view: `count` is 1 and view 0 is view `index`, so a per-view pass's shaders use the same code as a multiview
        /// pass with one view.
        [[nodiscard]] ViewGpuBlock gpu_block_for_view(u32 index) const noexcept;

        /// World-space position of a view (from its view matrix).
        [[nodiscard]] glm::vec3 position(u32 index) const noexcept;

        /// A single view in the middle of all of them: the mean position, the first view's orientation, and a projection wide enough that anything any view sees,
        /// it sees. For work every view shares (fog froxels, a shared light list, audio listening position). One view returns that view.
        [[nodiscard]] ViewDesc center_view() const noexcept;

        /// Whether a sphere is visible to at least one view (exact, not a bounding approximation): what shared culling uses so one list serves every view.
        [[nodiscard]] bool sphere_visible(const glm::vec3 &center, f32 radius) const noexcept;

        /// Whether view `index` sees the sphere. (`sphere_visible` is the OR of this over every view.)
        [[nodiscard]] bool sphere_visible_in_view(u32 index, const glm::vec3 &center, f32 radius) const noexcept;

      private:
        ViewDesc views_[max_views]{};
        u32 count_ = 1;
    };

    [[nodiscard]] std::string to_string(ViewSetError error);

} // namespace SFT::Renderer
