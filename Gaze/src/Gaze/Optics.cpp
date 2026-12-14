#include <Gaze/Optics.hpp>

#include <algorithm>
#include <cmath>

namespace SFT::Gaze {

    ViewOptics optics_from_display(const DisplayGeometry &display) noexcept {
        const f32 distance = std::max(display.viewing_distance_mm, 1.0f);
        ViewOptics optics;
        optics.tan_right = 0.5f * display.width_mm / distance;
        optics.tan_left = -optics.tan_right;
        optics.tan_up = 0.5f * display.height_mm / distance;
        optics.tan_down = -optics.tan_up;
        optics.width_px = std::max(display.width_px, 1u);
        optics.height_px = std::max(display.height_px, 1u);
        return optics;
    }

    ViewOptics optics_from_fov(f32 angle_left, f32 angle_right, f32 angle_up, f32 angle_down, u32 width_px, u32 height_px) noexcept {
        ViewOptics optics;
        optics.tan_left = std::tan(angle_left);
        optics.tan_right = std::tan(angle_right);
        optics.tan_up = std::tan(angle_up);
        optics.tan_down = std::tan(angle_down);
        optics.width_px = std::max(width_px, 1u);
        optics.height_px = std::max(height_px, 1u);
        return optics;
    }

    glm::vec3 direction_from_pixel(const ViewOptics &optics, glm::vec2 pixel) noexcept {
        const f32 u = pixel.x / static_cast<f32>(optics.width_px);
        const f32 v = pixel.y / static_cast<f32>(optics.height_px);
        const f32 tan_x = optics.tan_left + (optics.tan_right - optics.tan_left) * u;
        const f32 tan_y = optics.tan_up + (optics.tan_down - optics.tan_up) * v;
        return glm::normalize(glm::vec3(tan_x, tan_y, -1.0f));
    }

    std::optional<glm::vec2> pixel_from_direction(const ViewOptics &optics, glm::vec3 direction) noexcept {
        if (!(direction.z < -1e-6f)) {
            return std::nullopt;
        }
        const f32 tan_x = direction.x / -direction.z;
        const f32 tan_y = direction.y / -direction.z;
        const f32 u = (tan_x - optics.tan_left) / (optics.tan_right - optics.tan_left);
        const f32 v = (tan_y - optics.tan_up) / (optics.tan_down - optics.tan_up);
        return glm::vec2(u * static_cast<f32>(optics.width_px), v * static_cast<f32>(optics.height_px));
    }

    f32 angle_between_deg(glm::vec3 a, glm::vec3 b) noexcept {
        const f32 length = glm::length(a) * glm::length(b);
        if (!(length > 1e-12f)) {
            return 0.0f;
        }
        return glm::degrees(std::acos(std::clamp(glm::dot(a, b) / length, -1.0f, 1.0f)));
    }

    f32 pixels_per_degree(const ViewOptics &optics) noexcept {
        const f32 half_angle_left = std::atan(-optics.tan_left);
        const f32 half_angle_right = std::atan(optics.tan_right);
        const f32 degrees = glm::degrees(half_angle_left + half_angle_right);
        return degrees > 1e-6f ? static_cast<f32>(optics.width_px) / degrees : 0.0f;
    }

    glm::vec2 window_pixel_from_screen_point(glm::vec2 screen_point, const DisplayGeometry &display, const DisplayRect &window) noexcept {
        return glm::vec2(screen_point.x * static_cast<f32>(display.width_px) - window.x, screen_point.y * static_cast<f32>(display.height_px) - window.y);
    }

    bool pixel_in_window(glm::vec2 pixel, const DisplayRect &window) noexcept {
        return pixel.x >= 0.0f && pixel.y >= 0.0f && pixel.x < window.width && pixel.y < window.height;
    }

} // namespace SFT::Gaze
