//! Raw `cxx` bindings for `SFT::Engine::Text3d`: text that lives in the 3D scene, drawn from the shared glyph atlas so it stays sharp at
//! any distance. The font is described with the UI bridge's `FontSpecDesc` (family or role, weight, features, variations, language).
//!
//! A handle of 0 means the text could not be made (its font or layout failed); the reason is in `error`.

#[cxx::bridge(namespace = "sturdy_rs::text3d")]
pub mod ffi {
    /// `SFT::Renderer::Text3dLayoutOptions`.
    #[derive(Debug, Clone, Copy, Default)]
    struct Text3dOptions {
        /// Wrap lines at `max_width_em` ems when set.
        has_max_width: bool,
        max_width_em: f32,
        /// 0 = start, 1 = center, 2 = end.
        alignment: u8,
        /// 0 = baseline, 1 = top, 2 = middle, 3 = bottom.
        anchor: u8,
        /// Extra space between lines as a multiple of the font's own line height (0 = the font's).
        line_spacing: f32,
    }

    /// `SFT::Renderer::Text3dSettings`.
    #[derive(Debug, Clone, Copy, Default)]
    struct Text3dSettings {
        depth_test: bool,
        max_glyphs: u32,
        /// 0 = auto, 1 = SDF, 2 = MSDF.
        raster: u8,
        min_em_px: f32,
    }

    /// What a handle was made with, plus the size of the laid-out block.
    #[derive(Debug, Clone, Default)]
    struct Text3dInfo {
        /// False for a handle that does not exist.
        found: bool,
        text: String,
        options: Text3dOptions,
        transform: [f32; 16],
        size: f32,
        color: [f32; 4],
        billboard: bool,
        /// Size of the laid-out text block in ems.
        width_em: f32,
        height_em: f32,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/shim.hpp");
        include!("sturdy_rs/ui.hpp");
        include!("sturdy_rs/text3d.hpp");

        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;
        #[namespace = "sturdy_rs::ui"]
        type FontSpecDesc = crate::ui::ffi::FontSpecDesc;

        #[allow(clippy::too_many_arguments)]
        fn text3d_add(
            engine: Pin<&mut EngineView>,
            text: &str,
            font: &FontSpecDesc,
            options: &Text3dOptions,
            transform: [f32; 16],
            size: f32,
            color: [f32; 4],
            billboard: bool,
            error: &mut String,
        ) -> u32;
        fn text3d_remove(engine: Pin<&mut EngineView>, handle: u32);
        fn text3d_clear(engine: Pin<&mut EngineView>);
        fn text3d_count(engine: &EngineView) -> usize;
        fn text3d_get(engine: &EngineView, handle: u32) -> Text3dInfo;

        fn text3d_set_transform(engine: Pin<&mut EngineView>, handle: u32, transform: [f32; 16]) -> bool;
        fn text3d_set_color(engine: Pin<&mut EngineView>, handle: u32, color: [f32; 4]) -> bool;
        fn text3d_set_size(engine: Pin<&mut EngineView>, handle: u32, size: f32) -> bool;
        fn text3d_set_billboard(engine: Pin<&mut EngineView>, handle: u32, billboard: bool) -> bool;
        fn text3d_set_text(engine: Pin<&mut EngineView>, handle: u32, text: &str, error: &mut String) -> bool;
        fn text3d_set_font(engine: Pin<&mut EngineView>, handle: u32, font: &FontSpecDesc, error: &mut String) -> bool;
        fn text3d_set_layout(engine: Pin<&mut EngineView>, handle: u32, options: &Text3dOptions) -> bool;

        fn text3d_enabled(engine: &EngineView) -> bool;
        fn text3d_set_enabled(engine: Pin<&mut EngineView>, enabled: bool);
        fn text3d_settings(engine: &EngineView) -> Text3dSettings;
        fn text3d_set_settings(engine: Pin<&mut EngineView>, settings: &Text3dSettings);
    }
}
