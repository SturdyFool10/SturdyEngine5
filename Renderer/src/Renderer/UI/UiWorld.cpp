#include <Renderer/UI/UiWorld.hpp>

#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

namespace SFT::UI {

    std::optional<glm::vec2> ui_uv_at_ray(const UiWorldPlane &plane, glm::vec3 ray_origin, glm::vec3 ray_direction,
                                          bool allow_outside) noexcept {
        const glm::vec3 normal = glm::cross(plane.u_axis, plane.v_axis);
        const f32 normal_length_squared = glm::dot(normal, normal);
        if (normal_length_squared <= 0.0f) {
            return std::nullopt;
        }
        const f32 denominator = glm::dot(normal, ray_direction);
        if (std::abs(denominator) < 1.0e-8f) {
            return std::nullopt;
        }
        const f32 t = glm::dot(normal, plane.origin - ray_origin) / denominator;
        if (t < 0.0f) {
            return std::nullopt;
        }
        const glm::vec3 offset = ray_origin + ray_direction * t - plane.origin;
        // Solve offset = u * u_axis + v * v_axis in the plane's (possibly skewed) basis.
        const f32 uu = glm::dot(plane.u_axis, plane.u_axis);
        const f32 uv_dot = glm::dot(plane.u_axis, plane.v_axis);
        const f32 vv = glm::dot(plane.v_axis, plane.v_axis);
        const f32 ou = glm::dot(offset, plane.u_axis);
        const f32 ov = glm::dot(offset, plane.v_axis);
        const f32 determinant = uu * vv - uv_dot * uv_dot;
        if (std::abs(determinant) < 1.0e-12f) {
            return std::nullopt;
        }
        const glm::vec2 result{(ou * vv - ov * uv_dot) / determinant, (ov * uu - ou * uv_dot) / determinant};
        if (!allow_outside && (result.x < 0.0f || result.x > 1.0f || result.y < 0.0f || result.y > 1.0f)) {
            return std::nullopt;
        }
        return result;
    }

    glm::vec2 ui_pixel_from_uv(glm::vec2 uv, glm::vec2 ui_extent) noexcept { return uv * ui_extent; }

    UiRay ui_ray_through_pixel(const glm::mat4 &inverse_view_projection, glm::vec3 camera_position, glm::vec2 pixel, glm::vec2 frame_extent, bool reversed_z) noexcept {
        const glm::vec2 uv = (pixel + 0.5f) / glm::max(frame_extent, glm::vec2{1.0f});
        const glm::vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, reversed_z ? 0.0f : 1.0f, 1.0f};
        const glm::vec4 world = inverse_view_projection * clip;
        const f32 w = std::abs(world.w) < 1.0e-6f ? 1.0e-6f : world.w;
        return UiRay{camera_position, glm::vec3{world} / w - camera_position};
    }

    std::optional<glm::vec2> ui_pixel_at_screen(const UiWorldPlane &plane, const glm::mat4 &inverse_view_projection, glm::vec3 camera_position, glm::vec2 screen_pixel,
                                                glm::vec2 frame_extent, glm::vec2 ui_extent, bool reversed_z) noexcept {
        const UiRay ray = ui_ray_through_pixel(inverse_view_projection, camera_position, screen_pixel, frame_extent, reversed_z);
        const auto uv = ui_uv_at_ray(plane, ray.origin, ray.direction);
        if (!uv) return std::nullopt;
        return ui_pixel_from_uv(*uv, ui_extent);
    }

} // namespace SFT::UI
