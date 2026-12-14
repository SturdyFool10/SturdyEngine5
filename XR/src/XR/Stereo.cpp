#include <XR/Stereo.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace SFT::XR {

    namespace {

        /// Half-angles at or beyond this are treated as the widest a single frustum can describe (a tangent past it is unusable).
        constexpr f32 widest_half_angle = 1.5f;

        [[nodiscard]] f32 clamp_angle(f32 angle) noexcept { return std::clamp(angle, -widest_half_angle, widest_half_angle); }

    } // namespace

    f32 StereoViews::interpupillary_distance() const noexcept {
        if (count < 2) {
            return 0.0f;
        }
        return glm::distance(eyes[0].pose.position, eyes[1].pose.position);
    }

    glm::mat4 projection_from_fov(const Fov &fov, const ProjectionOptions &options) noexcept {
        const f32 tan_left = std::tan(fov.left);
        const f32 tan_right = std::tan(fov.right);
        const f32 tan_up = std::tan(fov.up);
        const f32 tan_down = std::tan(fov.down);
        const f32 width = tan_right - tan_left;
        const f32 height = tan_up - tan_down;
        const f32 near_clip = options.near_clip;
        const f32 far_clip = options.far_clip;
        const bool finite_ok = options.infinite_far || (far_clip > near_clip);
        if (!(width > 0.0f) || !(height > 0.0f) || !(near_clip > 0.0f) || !finite_ok || !std::isfinite(width) || !std::isfinite(height)) {
            return glm::mat4(1.0f);
        }

        // x_ndc = (2 x / -z - (tr + tl)) / (tr - tl), likewise for y; depth A*z + B over -z, mapping near/far to 0/1 (or 1/0 reversed).
        f32 depth_a;
        f32 depth_b;
        if (options.reverse_z) {
            if (options.infinite_far) {
                depth_a = 0.0f;
                depth_b = near_clip;
            } else {
                depth_a = near_clip / (far_clip - near_clip);
                depth_b = near_clip * far_clip / (far_clip - near_clip);
            }
        } else if (options.infinite_far) {
            depth_a = -1.0f;
            depth_b = -near_clip;
        } else {
            depth_a = far_clip / (near_clip - far_clip);
            depth_b = near_clip * far_clip / (near_clip - far_clip);
        }

        glm::mat4 projection(0.0f);
        projection[0][0] = 2.0f / width;
        projection[1][1] = 2.0f / height;
        projection[2][0] = (tan_right + tan_left) / width;
        projection[2][1] = (tan_up + tan_down) / height;
        projection[2][2] = depth_a;
        projection[2][3] = -1.0f;
        projection[3][2] = depth_b;
        return projection;
    }

    glm::mat4 pose_matrix(const Pose &pose) noexcept {
        glm::mat4 matrix = glm::mat4_cast(glm::normalize(pose.orientation));
        matrix[3] = glm::vec4(pose.position, 1.0f);
        return matrix;
    }

    glm::mat4 view_from_pose(const Pose &pose) noexcept {
        // A rigid transform's inverse is its transposed rotation and the rotated, negated translation: exact, and cheaper than a general inverse.
        const glm::mat3 rotation_transposed = glm::transpose(glm::mat3_cast(glm::normalize(pose.orientation)));
        glm::mat4 view(rotation_transposed);
        view[3] = glm::vec4(-(rotation_transposed * pose.position), 1.0f);
        return view;
    }

    Pose compose(const Pose &parent, const Pose &child) noexcept {
        const glm::quat parent_rotation = glm::normalize(parent.orientation);
        return Pose{parent.position + parent_rotation * child.position, glm::normalize(parent_rotation * child.orientation)};
    }

    CullingView culling_view(std::span<const EyeView> eyes) noexcept {
        if (eyes.empty()) {
            return {};
        }
        if (eyes.size() == 1) {
            return CullingView{eyes[0].pose, eyes[0].fov};
        }

        // Common frame: the mean position, and the mean orientation (signs aligned so opposite quaternions for the same rotation do not cancel).
        glm::vec3 center(0.0f);
        glm::vec4 summed(0.0f);
        const glm::quat reference = glm::normalize(eyes[0].pose.orientation);
        for (const EyeView &eye : eyes) {
            center += eye.pose.position;
            const glm::quat q = glm::normalize(eye.pose.orientation);
            const f32 sign = glm::dot(q, reference) < 0.0f ? -1.0f : 1.0f;
            summed += glm::vec4(q.x, q.y, q.z, q.w) * sign;
        }
        center /= static_cast<f32>(eyes.size());
        const f32 summed_length = glm::length(summed);
        const glm::quat orientation = summed_length > 1e-6f ? glm::normalize(glm::quat(summed.w, summed.x, summed.y, summed.z)) : reference;
        const glm::quat to_center = glm::inverse(orientation);

        // The union of every eye's four corner rays, as angles in the common frame. A frustum plane through the apex is fixed by the angle of the
        // ray in the plane it bounds, so the extreme corner angles give the tightest pyramid with the same directions.
        f32 left = widest_half_angle;
        f32 right = -widest_half_angle;
        f32 down = widest_half_angle;
        f32 up = -widest_half_angle;
        for (const EyeView &eye : eyes) {
            const glm::quat relative = to_center * glm::normalize(eye.pose.orientation);
            const std::array<f32, 2> xs{std::tan(eye.fov.left), std::tan(eye.fov.right)};
            const std::array<f32, 2> ys{std::tan(eye.fov.down), std::tan(eye.fov.up)};
            for (const f32 x : xs) {
                for (const f32 y : ys) {
                    const glm::vec3 ray = relative * glm::normalize(glm::vec3(x, y, -1.0f));
                    const f32 angle_x = std::atan2(ray.x, -ray.z);
                    const f32 angle_y = std::atan2(ray.y, -ray.z);
                    left = std::min(left, angle_x);
                    right = std::max(right, angle_x);
                    down = std::min(down, angle_y);
                    up = std::max(up, angle_y);
                }
            }
        }
        const Fov fov{clamp_angle(left), clamp_angle(right), clamp_angle(up), clamp_angle(down)};

        // Pull the apex back (along +Z in the common frame) until every eye's own apex is inside the pyramid. A ray that starts inside a cone and
        // points along it stays inside, so containing the apexes and the directions contains the eyes' whole frusta.
        const f32 tan_left = std::tan(fov.left);
        const f32 tan_right = std::tan(fov.right);
        const f32 tan_up = std::tan(fov.up);
        const f32 tan_down = std::tan(fov.down);
        f32 back = 0.0f;
        // A plane keeps a point (offset across, depth along -Z from the apex at `back`) inside when offset is at most tangent * (back - depth) on the
        // side the tangent points to; solving for `back` gives the same expression for all four planes (it divides by a tangent of the matching sign).
        const auto need = [&back](f32 offset, f32 tangent, f32 depth) {
            if (std::fabs(tangent) < 1e-6f) {
                return;
            }
            back = std::max(back, depth + offset / tangent);
        };
        for (const EyeView &eye : eyes) {
            const glm::vec3 local = to_center * (eye.pose.position - center);
            back = std::max(back, local.z); // the apex must not be in front of an eye
            need(local.x, tan_left, local.z);
            need(local.x, tan_right, local.z);
            need(local.y, tan_down, local.z);
            need(local.y, tan_up, local.z);
        }

        return CullingView{Pose{center + orientation * glm::vec3(0.0f, 0.0f, back), orientation}, fov};
    }

} // namespace SFT::XR
