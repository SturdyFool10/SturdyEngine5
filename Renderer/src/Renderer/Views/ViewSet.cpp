#include <Renderer/Views/ViewSet.hpp>

#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace SFT::Renderer {

    namespace {

        bool finite(const glm::mat4 &m) noexcept {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
            return true;
        }

        glm::mat4 previous_of(const ViewDesc &v) noexcept { return v.has_previous ? v.previous_view_projection : v.projection * v.view; }

        ViewGpuData pack(const ViewDesc &v, u32 index) noexcept {
            ViewGpuData out;
            out.view = v.view;
            out.projection = v.projection;
            out.view_projection = v.projection * v.view;
            out.inverse_view_projection = glm::inverse(out.view_projection);
            out.previous_view_projection = previous_of(v);
            const glm::vec3 position = glm::vec3(glm::inverse(v.view)[3]);
            out.position_near = glm::vec4(position, v.near_plane);
            out.far_index = glm::vec4(v.far_plane, static_cast<f32>(index), 0.0f, 0.0f);
            return out;
        }

        /// The six planes of a view-projection (Gribb-Hartmann), for a 0..1 depth range: left, right, bottom, top, near, far; normals point inward.
        std::array<glm::vec4, 6> frustum_planes(const glm::mat4 &vp) noexcept {
            const glm::vec4 r0{vp[0][0], vp[1][0], vp[2][0], vp[3][0]};
            const glm::vec4 r1{vp[0][1], vp[1][1], vp[2][1], vp[3][1]};
            const glm::vec4 r2{vp[0][2], vp[1][2], vp[2][2], vp[3][2]};
            const glm::vec4 r3{vp[0][3], vp[1][3], vp[2][3], vp[3][3]};
            std::array<glm::vec4, 6> planes = {r3 + r0, r3 - r0, r3 + r1, r3 - r1, r2, r3 - r2};
            for (glm::vec4 &plane : planes) {
                const f32 length = glm::length(glm::vec3(plane));
                if (length > 0.0f) plane /= length;
            }
            return planes;
        }

    } // namespace

    ViewSet ViewSet::single(const ViewDesc &view) {
        ViewSet set;
        set.views_[0] = view;
        set.count_ = 1;
        return set;
    }

    std::expected<ViewSet, ViewSetError> ViewSet::create(std::span<const ViewDesc> views) {
        if (views.empty() || views.size() > max_views) return std::unexpected(ViewSetError::BadCount);
        ViewSet set;
        set.count_ = static_cast<u32>(views.size());
        for (u32 i = 0; i < set.count_; ++i) {
            const ViewDesc &v = views[i];
            if (!finite(v.view) || !finite(v.projection) || (v.has_previous && !finite(v.previous_view_projection))) return std::unexpected(ViewSetError::BadMatrix);
            if (std::abs(glm::determinant(v.projection * v.view)) < 1e-30f) return std::unexpected(ViewSetError::BadMatrix);
            set.views_[i] = v;
        }
        return set;
    }

    ViewGpuBlock ViewSet::gpu_block() const noexcept {
        ViewGpuBlock block;
        block.count = count_;
        for (u32 i = 0; i < count_; ++i) block.views[i] = pack(views_[i], i);
        return block;
    }

    ViewGpuBlock ViewSet::gpu_block_for_view(u32 index) const noexcept {
        ViewGpuBlock block;
        block.count = 1;
        block.views[0] = pack(view(index), index < count_ ? index : 0);
        return block;
    }

    glm::vec3 ViewSet::position(u32 index) const noexcept { return glm::vec3(glm::inverse(view(index).view)[3]); }

    ViewDesc ViewSet::center_view() const noexcept {
        if (count_ == 1) return views_[0];
        // Mean position, first view's orientation.
        glm::vec3 mean{0.0f};
        for (u32 i = 0; i < count_; ++i) mean += position(i);
        mean /= static_cast<f32>(count_);
        glm::mat4 world = glm::inverse(views_[0].view);
        world[3] = glm::vec4(mean, 1.0f);
        ViewDesc center = views_[0];
        center.view = glm::inverse(world);
        // A projection that sees everything any view sees from the new position is only possible for a symmetric frustum, so widen the first view's: the horizontal and
        // vertical extents become the largest tangent among the views (clip-space scale is 1/tan), conservative for the parallel-eye case VR uses.
        f32 scale_x = std::abs(views_[0].projection[0][0]);
        f32 scale_y = std::abs(views_[0].projection[1][1]);
        for (u32 i = 1; i < count_; ++i) {
            scale_x = std::min(scale_x, std::abs(views_[i].projection[0][0]));
            scale_y = std::min(scale_y, std::abs(views_[i].projection[1][1]));
        }
        center.projection[0][0] = std::copysign(scale_x, center.projection[0][0]);
        center.projection[1][1] = std::copysign(scale_y, center.projection[1][1]);
        center.projection[2][0] = 0.0f;
        center.projection[2][1] = 0.0f;
        center.has_previous = false;
        for (u32 i = 1; i < count_; ++i) {
            center.near_plane = std::min(center.near_plane, views_[i].near_plane);
            center.far_plane = std::max(center.far_plane, views_[i].far_plane);
        }
        return center;
    }

    bool ViewSet::sphere_visible_in_view(u32 index, const glm::vec3 &center, f32 radius) const noexcept {
        const auto planes = frustum_planes(view(index).projection * view(index).view);
        for (const glm::vec4 &plane : planes) {
            if (glm::dot(glm::vec3(plane), center) + plane.w < -radius) return false;
        }
        return true;
    }

    bool ViewSet::sphere_visible(const glm::vec3 &center, f32 radius) const noexcept {
        for (u32 i = 0; i < count_; ++i) {
            if (sphere_visible_in_view(i, center, radius)) return true;
        }
        return false;
    }

    std::string to_string(ViewSetError error) {
        switch (error) {
        case ViewSetError::BadCount: return "a frame has 1 to " + std::to_string(max_views) + " views";
        case ViewSetError::BadMatrix: return "a view matrix is not finite, or its view-projection is singular";
        }
        return "unknown view set error";
    }

} // namespace SFT::Renderer
