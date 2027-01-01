//! Raw `cxx` bindings for `SFT::Engine::DebugDraw`: lines, shapes and arrows drawn over the world for a number of seconds (0 = one frame).
//!
//! Colours are RGBA floats, matrices 16 column-major floats. A non-finite vertex would poison the line pipeline's bounds, so the
//! shim drops such a shape (the call returns `false`) instead of recording it.

#[cxx::bridge(namespace = "sturdy_rs::debug_draw")]
pub mod ffi {
    /// `SFT::Renderer::DebugDrawSettings`.
    #[derive(Debug, Clone, Copy)]
    struct DebugDrawSettings {
        /// Test against the scene depth (when the frame has a scene).
        depth_test: bool,
        /// Alpha multiplier for stretches behind geometry (0 hides them).
        occluded_alpha: f32,
        /// Segments beyond this are dropped.
        max_lines: u32,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/shim.hpp");
        include!("sturdy_rs/debug_draw.hpp");

        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;

        fn debug_draw_settings(engine: &EngineView) -> DebugDrawSettings;
        fn debug_draw_set_settings(engine: Pin<&mut EngineView>, settings: &DebugDrawSettings);
        fn debug_draw_enabled(engine: &EngineView) -> bool;
        fn debug_draw_set_enabled(engine: Pin<&mut EngineView>, enabled: bool);
        fn debug_draw_set_width(engine: Pin<&mut EngineView>, width_pixels: f32);
        fn debug_draw_clear(engine: Pin<&mut EngineView>);
        fn debug_draw_line_count(engine: &EngineView) -> u64;

        fn debug_draw_line(engine: Pin<&mut EngineView>, a: [f32; 3], b: [f32; 3], color: [f32; 4], seconds: f32) -> bool;
        /// `points` is `x, y, z` triples.
        fn debug_draw_polyline(engine: Pin<&mut EngineView>, points: &[f32], color: [f32; 4], closed: bool, seconds: f32) -> bool;
        fn debug_draw_cross(engine: Pin<&mut EngineView>, point: [f32; 3], size: f32, color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_box(engine: Pin<&mut EngineView>, min: [f32; 3], max: [f32; 3], color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_oriented_box(engine: Pin<&mut EngineView>, transform: [f32; 16], half_extents: [f32; 3], color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_sphere(engine: Pin<&mut EngineView>, center: [f32; 3], radius: f32, color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_circle(engine: Pin<&mut EngineView>, center: [f32; 3], normal: [f32; 3], radius: f32, color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_capsule(engine: Pin<&mut EngineView>, a: [f32; 3], b: [f32; 3], radius: f32, color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_cone(
            engine: Pin<&mut EngineView>,
            apex: [f32; 3],
            direction: [f32; 3],
            length: f32,
            half_angle_radians: f32,
            color: [f32; 4],
            seconds: f32,
        ) -> bool;
        fn debug_draw_arrow(engine: Pin<&mut EngineView>, from: [f32; 3], to: [f32; 3], color: [f32; 4], head_size: f32, seconds: f32) -> bool;
        fn debug_draw_axes(engine: Pin<&mut EngineView>, transform: [f32; 16], size: f32, seconds: f32) -> bool;
        fn debug_draw_frustum(engine: Pin<&mut EngineView>, inverse_view_projection: [f32; 16], color: [f32; 4], seconds: f32) -> bool;
        fn debug_draw_grid(
            engine: Pin<&mut EngineView>,
            center: [f32; 3],
            axis_u: [f32; 3],
            axis_v: [f32; 3],
            half_cells: u32,
            cell_size: f32,
            color: [f32; 4],
            seconds: f32,
        ) -> bool;
    }
}
