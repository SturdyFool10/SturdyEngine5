#pragma once

#include <Gaze/Types.hpp>

#include <optional>

namespace SFT::Gaze {

    /// How a view maps directions to pixels: a perspective view described by the tangents of its four edge angles and its size in pixels. One model
    /// covers an HMD eye (its OpenXR field of view) and a flat display seen from a distance (the angles the screen subtends at the user's eye), so gaze
    /// maths is written once.
    struct ViewOptics {
        /// tan of the half-angles to each edge, signed like OpenXR's (`tan_left` and `tan_down` are negative for a centred view).
        f32 tan_left = -1.0f;
        f32 tan_right = 1.0f;
        f32 tan_up = 1.0f;
        f32 tan_down = -1.0f;
        u32 width_px = 1;
        u32 height_px = 1;
    };

    /// A flat display and where the user sits.
    struct DisplayGeometry {
        f32 width_mm = 600.0f;
        f32 height_mm = 340.0f;
        /// Eye to screen centre.
        f32 viewing_distance_mm = 650.0f;
        u32 width_px = 2560;
        u32 height_px = 1440;
    };

    /// The optics of a flat display seen straight on from `viewing_distance_mm`.
    ///
    /// @param display Size, resolution and distance.
    ///
    /// @return The optics (a centred perspective view).
    /// @note This function does not throw exceptions.
    [[nodiscard]] ViewOptics optics_from_display(const DisplayGeometry &display) noexcept;

    /// The optics of an HMD eye.
    ///
    /// @param angle_left OpenXR's `angleLeft` and the other three half-angles, radians.
    /// @param width_px Render-target size.
    ///
    /// @return The optics.
    /// @note This function does not throw exceptions.
    [[nodiscard]] ViewOptics optics_from_fov(f32 angle_left, f32 angle_right, f32 angle_up, f32 angle_down, u32 width_px, u32 height_px) noexcept;

    /// The unit direction (view space: +X right, +Y up, -Z forward) through the centre of pixel `pixel` (origin top-left, +Y down).
    ///
    /// @param optics The view.
    /// @param pixel Pixel coordinates; fractional values address within a pixel.
    ///
    /// @return The direction.
    /// @note This function does not throw exceptions.
    [[nodiscard]] glm::vec3 direction_from_pixel(const ViewOptics &optics, glm::vec2 pixel) noexcept;

    /// The pixel a view-space direction lands on.
    ///
    /// @param optics The view.
    /// @param direction View-space direction (any length).
    ///
    /// @return The pixel, or nothing when the direction points away from the view (behind it). It may lie outside the image.
    /// @note This function does not throw exceptions.
    [[nodiscard]] std::optional<glm::vec2> pixel_from_direction(const ViewOptics &optics, glm::vec3 direction) noexcept;

    /// The angle in degrees between two directions.
    ///
    /// @param a First direction (any length).
    /// @param b Second direction (any length).
    ///
    /// @return 0 to 180.
    /// @note This function does not throw exceptions.
    [[nodiscard]] f32 angle_between_deg(glm::vec3 a, glm::vec3 b) noexcept;

    /// Pixels per degree at the centre of the view along x, a handy figure for sizing foveation rings and reading gaze error.
    ///
    /// @param optics The view.
    ///
    /// @return Pixels per degree (horizontal).
    /// @note This function does not throw exceptions.
    [[nodiscard]] f32 pixels_per_degree(const ViewOptics &optics) noexcept;

    /// A rectangle of the display, in display pixels (a window).
    struct DisplayRect {
        f32 x = 0.0f;
        f32 y = 0.0f;
        f32 width = 1.0f;
        f32 height = 1.0f;
    };

    /// Where a display tracker's normalized point lands in a window, in the window's own pixels.
    ///
    /// @param screen_point Normalized display coordinates (0,0 top-left; 1,1 bottom-right).
    /// @param display The display's resolution (only width_px and height_px are used).
    /// @param window The window's rectangle on that display.
    ///
    /// @return Window-relative pixels; may lie outside the window (the user looks elsewhere on the display).
    /// @note This function does not throw exceptions.
    [[nodiscard]] glm::vec2 window_pixel_from_screen_point(glm::vec2 screen_point, const DisplayGeometry &display, const DisplayRect &window) noexcept;

    /// Whether a window-relative pixel lies inside a window of the given size.
    ///
    /// @param pixel Window-relative pixel.
    /// @param window The window (only width and height are used).
    ///
    /// @note This function does not throw exceptions.
    [[nodiscard]] bool pixel_in_window(glm::vec2 pixel, const DisplayRect &window) noexcept;

} // namespace SFT::Gaze
