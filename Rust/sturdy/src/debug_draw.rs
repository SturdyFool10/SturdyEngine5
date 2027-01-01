//! Debug drawing: lines, boxes, spheres, arrows and other shapes drawn over the world for a number of seconds
//! (`SFT::Engine::DebugDraw`).
//!
//! ```ignore
//! let mut draw = engine.debug_draw();
//! draw.sphere(Vec3::new(0.0, 1.0, 0.0), 0.5, Vec4::new(1.0, 0.2, 0.2, 1.0), 0.0); // this frame only
//! draw.arrow(origin, origin + direction, Vec4::ONE, 0.0, 2.0);                  // for two seconds
//! ```
//!
//! A `seconds` of `0.0` draws the shape for one frame. Every shape call returns `false`, and draws nothing, when an argument is not finite
//! or `seconds` is negative (a NaN vertex would poison the line pipeline's bounds).

use core::pin::Pin;

use glam::{Mat4, Vec3, Vec4};
use sturdy_sys::debug_draw::ffi;
use sturdy_sys::EngineView;

/// How debug lines are drawn.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct DebugDrawSettings {
    /// Test against the scene depth (when the frame has a scene).
    pub depth_test: bool,
    /// Alpha multiplier for stretches behind geometry (0 hides them).
    pub occluded_alpha: f32,
    /// Segments beyond this are dropped.
    pub max_lines: u32,
}

/// Borrowed access to the engine's debug drawing. Reached via [`Engine::debug_draw`](crate::Engine::debug_draw).
pub struct DebugDraw<'a> {
    view: Pin<&'a mut EngineView>,
}

impl<'a> DebugDraw<'a> {
    pub(crate) fn new(view: Pin<&'a mut EngineView>) -> Self {
        Self { view }
    }

    /// The current settings.
    pub fn settings(&self) -> DebugDrawSettings {
        let raw = ffi::debug_draw_settings(&self.view);
        DebugDrawSettings { depth_test: raw.depth_test, occluded_alpha: raw.occluded_alpha, max_lines: raw.max_lines }
    }

    pub fn set_settings(&mut self, settings: DebugDrawSettings) {
        ffi::debug_draw_set_settings(
            self.view.as_mut(),
            &ffi::DebugDrawSettings { depth_test: settings.depth_test, occluded_alpha: settings.occluded_alpha, max_lines: settings.max_lines },
        );
    }

    /// Whether debug shapes are drawn at all.
    pub fn enabled(&self) -> bool {
        ffi::debug_draw_enabled(&self.view)
    }

    pub fn set_enabled(&mut self, enabled: bool) {
        ffi::debug_draw_set_enabled(self.view.as_mut(), enabled);
    }

    /// Line width in pixels.
    pub fn set_width(&mut self, width_pixels: f32) {
        ffi::debug_draw_set_width(self.view.as_mut(), width_pixels);
    }

    /// Drops every recorded shape, including the ones still counting down.
    pub fn clear(&mut self) {
        ffi::debug_draw_clear(self.view.as_mut());
    }

    /// How many line segments are recorded right now.
    pub fn line_count(&self) -> u64 {
        ffi::debug_draw_line_count(&self.view)
    }

    pub fn line(&mut self, a: Vec3, b: Vec3, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_line(self.view.as_mut(), a.to_array(), b.to_array(), color.to_array(), seconds)
    }

    /// Connected segments through `points`; `closed` joins the last back to the first.
    pub fn polyline(&mut self, points: &[Vec3], color: Vec4, closed: bool, seconds: f32) -> bool {
        let flat: Vec<f32> = points.iter().flat_map(|point| point.to_array()).collect();
        ffi::debug_draw_polyline(self.view.as_mut(), &flat, color.to_array(), closed, seconds)
    }

    /// Three axis-aligned segments crossing at `point`, `size` long in total.
    pub fn cross(&mut self, point: Vec3, size: f32, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_cross(self.view.as_mut(), point.to_array(), size, color.to_array(), seconds)
    }

    /// An axis-aligned box.
    pub fn box_(&mut self, min: Vec3, max: Vec3, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_box(self.view.as_mut(), min.to_array(), max.to_array(), color.to_array(), seconds)
    }

    /// A box of `half_extents` placed by `transform`.
    pub fn oriented_box(&mut self, transform: Mat4, half_extents: Vec3, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_oriented_box(self.view.as_mut(), transform.to_cols_array(), half_extents.to_array(), color.to_array(), seconds)
    }

    pub fn sphere(&mut self, center: Vec3, radius: f32, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_sphere(self.view.as_mut(), center.to_array(), radius, color.to_array(), seconds)
    }

    /// A circle in the plane through `center` with the given `normal`.
    pub fn circle(&mut self, center: Vec3, normal: Vec3, radius: f32, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_circle(self.view.as_mut(), center.to_array(), normal.to_array(), radius, color.to_array(), seconds)
    }

    /// A capsule whose axis runs from `a` to `b`.
    pub fn capsule(&mut self, a: Vec3, b: Vec3, radius: f32, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_capsule(self.view.as_mut(), a.to_array(), b.to_array(), radius, color.to_array(), seconds)
    }

    /// A cone from `apex` along `direction`, `length` long, opening by `half_angle_radians`.
    pub fn cone(&mut self, apex: Vec3, direction: Vec3, length: f32, half_angle_radians: f32, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_cone(self.view.as_mut(), apex.to_array(), direction.to_array(), length, half_angle_radians, color.to_array(), seconds)
    }

    /// An arrow; a `head_size` of 0 picks one from the length.
    pub fn arrow(&mut self, from: Vec3, to: Vec3, color: Vec4, head_size: f32, seconds: f32) -> bool {
        ffi::debug_draw_arrow(self.view.as_mut(), from.to_array(), to.to_array(), color.to_array(), head_size, seconds)
    }

    /// The x (red), y (green) and z (blue) axes of `transform`, each `size` long.
    pub fn axes(&mut self, transform: Mat4, size: f32, seconds: f32) -> bool {
        ffi::debug_draw_axes(self.view.as_mut(), transform.to_cols_array(), size, seconds)
    }

    /// The frustum a view-projection describes, given its inverse.
    pub fn frustum(&mut self, inverse_view_projection: Mat4, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_frustum(self.view.as_mut(), inverse_view_projection.to_cols_array(), color.to_array(), seconds)
    }

    /// A grid of `2 * half_cells` cells a side in the plane spanned by `axis_u` and `axis_v`.
    #[allow(clippy::too_many_arguments)]
    pub fn grid(&mut self, center: Vec3, axis_u: Vec3, axis_v: Vec3, half_cells: u32, cell_size: f32, color: Vec4, seconds: f32) -> bool {
        ffi::debug_draw_grid(
            self.view.as_mut(),
            center.to_array(),
            axis_u.to_array(),
            axis_v.to_array(),
            half_cells,
            cell_size,
            color.to_array(),
            seconds,
        )
    }
}
