//! Text that lives in the 3D scene (`SFT::Engine::Text3d`): world-space glyphs drawn from the same glyph atlas as the UI, so it stays sharp
//! at any distance. Each glyph picks the single-channel or multi-channel distance field from how big it appears on screen.
//!
//! ```ignore
//! let label = engine.text_3d().add(&Text3dDesc::new("Hello").size(0.25).color(Vec4::ONE).at(Vec3::new(0.0, 2.0, 0.0)))?;
//! engine.text_3d().set_text(label, "Hello again")?;
//! ```
//!
//! The font is a [`FontRequest`] like any other (family or role, weight, OpenType features, variable-font axes, language). Text lies in its local
//! xy plane, x the reading direction and y up, or turns to face the camera with [`Text3dDesc::billboard`]. It is drawn over the finished frame
//! with a depth test against the scene: no lighting, no bloom.

use core::pin::Pin;

use glam::{Mat4, Vec3, Vec4};
use sturdy_sys::text3d::ffi;
use sturdy_sys::EngineView;

use crate::ui::{FontRequest, FontRole};

/// A 3D text in the scene. Not valid after [`Text3d::remove`] or [`Text3d::clear`].
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct Text3dId(pub u32);

/// Where lines start, within the block.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum TextAlign {
    #[default]
    Start = 0,
    Center = 1,
    End = 2,
}

/// Which point of the text block sits at the text's origin.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum Text3dAnchor {
    /// Left end of the first line's baseline (centred or right-aligned text is anchored at its centre or right end instead).
    #[default]
    Baseline = 0,
    Top = 1,
    Middle = 2,
    Bottom = 3,
}

/// How a text is laid out.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Text3dLayout {
    /// Wrap lines at this width, in ems; `None` = no wrapping.
    pub max_width_em: Option<f32>,
    pub alignment: TextAlign,
    pub anchor: Text3dAnchor,
    /// Extra space between lines as a multiple of the font's own line height (0 = the font's).
    pub line_spacing: f32,
}

impl Text3dLayout {
    fn to_ffi(self) -> ffi::Text3dOptions {
        ffi::Text3dOptions {
            has_max_width: self.max_width_em.is_some(),
            max_width_em: self.max_width_em.unwrap_or(0.0),
            alignment: self.alignment as u8,
            anchor: self.anchor as u8,
            line_spacing: self.line_spacing,
        }
    }

    fn from_ffi(raw: &ffi::Text3dOptions) -> Self {
        Self {
            max_width_em: raw.has_max_width.then_some(raw.max_width_em),
            alignment: match raw.alignment {
                1 => TextAlign::Center,
                2 => TextAlign::End,
                _ => TextAlign::Start,
            },
            anchor: match raw.anchor {
                1 => Text3dAnchor::Top,
                2 => Text3dAnchor::Middle,
                3 => Text3dAnchor::Bottom,
                _ => Text3dAnchor::Baseline,
            },
            line_spacing: raw.line_spacing,
        }
    }
}

/// Which distance field glyphs are drawn from.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum RasterPreference {
    /// Picked per glyph, per frame, from its on-screen size.
    #[default]
    Auto = 0,
    /// Single-channel: cheap and smooth, rounds off sharp corners when magnified.
    Sdf = 1,
    /// Multi-channel: sharp corners at any magnification, a little noisier when tiny.
    Msdf = 2,
}

/// Rendering settings for every 3D text.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Text3dSettings {
    /// Hide the parts of the text behind scene geometry (no effect in a frame without a scene depth buffer).
    pub depth_test: bool,
    /// Glyph quads drawn per frame at most.
    pub max_glyphs: u32,
    pub raster: RasterPreference,
    /// Glyphs smaller than this on screen (em height in pixels) are not drawn.
    pub min_em_px: f32,
}

/// A text to add.
#[derive(Debug, Clone, PartialEq)]
pub struct Text3dDesc {
    pub text: String,
    pub font: FontRequest,
    pub layout: Text3dLayout,
    /// Text space to world; the anchor point lands on its translation.
    pub transform: Mat4,
    /// World units per em.
    pub size: f32,
    pub color: Vec4,
    /// Turn to face the camera.
    pub billboard: bool,
}

impl Text3dDesc {
    /// `text` in the engine's UI font, one world unit per em, white, at the origin.
    pub fn new(text: impl Into<String>) -> Self {
        Self {
            text: text.into(),
            font: FontRequest::new(FontRole::Ui),
            layout: Text3dLayout::default(),
            transform: Mat4::IDENTITY,
            size: 1.0,
            color: Vec4::ONE,
            billboard: false,
        }
    }

    #[must_use]
    pub fn font(mut self, font: FontRequest) -> Self {
        self.font = font;
        self
    }

    #[must_use]
    pub fn layout(mut self, layout: Text3dLayout) -> Self {
        self.layout = layout;
        self
    }

    /// Places the text at `position`, unrotated.
    #[must_use]
    pub fn at(mut self, position: Vec3) -> Self {
        self.transform = Mat4::from_translation(position);
        self
    }

    #[must_use]
    pub fn transform(mut self, transform: Mat4) -> Self {
        self.transform = transform;
        self
    }

    #[must_use]
    pub fn size(mut self, size: f32) -> Self {
        self.size = size;
        self
    }

    #[must_use]
    pub fn color(mut self, color: Vec4) -> Self {
        self.color = color;
        self
    }

    #[must_use]
    pub fn billboard(mut self, billboard: bool) -> Self {
        self.billboard = billboard;
        self
    }
}

/// What a handle was made with (kept current by the setters), and the size of its laid-out block.
#[derive(Debug, Clone, PartialEq)]
pub struct Text3dInfo {
    pub desc_text: String,
    pub layout: Text3dLayout,
    pub transform: Mat4,
    pub size: f32,
    pub color: Vec4,
    pub billboard: bool,
    /// Size of the laid-out text block in ems.
    pub block_size_em: (f32, f32),
}

/// Borrowed access to the engine's 3D text. Reached via [`Engine::text_3d`](crate::Engine::text_3d).
pub struct Text3d<'a> {
    view: Pin<&'a mut EngineView>,
}

impl<'a> Text3d<'a> {
    pub(crate) fn new(view: Pin<&'a mut EngineView>) -> Self {
        Self { view }
    }

    /// Adds a text; fails when its font or layout cannot be made.
    pub fn add(&mut self, desc: &Text3dDesc) -> Result<Text3dId, String> {
        let mut error = String::new();
        let handle = ffi::text3d_add(
            self.view.as_mut(),
            &desc.text,
            &desc.font.to_ffi(),
            &desc.layout.to_ffi(),
            desc.transform.to_cols_array(),
            desc.size,
            desc.color.to_array(),
            desc.billboard,
            &mut error,
        );
        if handle == 0 { Err(error) } else { Ok(Text3dId(handle)) }
    }

    pub fn remove(&mut self, id: Text3dId) {
        ffi::text3d_remove(self.view.as_mut(), id.0);
    }

    /// Removes every text.
    pub fn clear(&mut self) {
        ffi::text3d_clear(self.view.as_mut());
    }

    /// How many texts exist.
    pub fn count(&self) -> usize {
        ffi::text3d_count(&self.view)
    }

    /// What `id` was made with, or `None` for a handle that does not exist.
    pub fn get(&self, id: Text3dId) -> Option<Text3dInfo> {
        let raw = ffi::text3d_get(&self.view, id.0);
        raw.found.then(|| Text3dInfo {
            desc_text: raw.text,
            layout: Text3dLayout::from_ffi(&raw.options),
            transform: Mat4::from_cols_array(&raw.transform),
            size: raw.size,
            color: Vec4::from_array(raw.color),
            billboard: raw.billboard,
            block_size_em: (raw.width_em, raw.height_em),
        })
    }

    // -- Cheap changes: no re-layout. Each returns false for a handle that does not exist (or a non-finite value). ------------------------

    pub fn set_transform(&mut self, id: Text3dId, transform: Mat4) -> bool {
        ffi::text3d_set_transform(self.view.as_mut(), id.0, transform.to_cols_array())
    }

    pub fn set_color(&mut self, id: Text3dId, color: Vec4) -> bool {
        ffi::text3d_set_color(self.view.as_mut(), id.0, color.to_array())
    }

    pub fn set_size(&mut self, id: Text3dId, size: f32) -> bool {
        ffi::text3d_set_size(self.view.as_mut(), id.0, size)
    }

    pub fn set_billboard(&mut self, id: Text3dId, billboard: bool) -> bool {
        ffi::text3d_set_billboard(self.view.as_mut(), id.0, billboard)
    }

    // -- Changes that lay the text out again. -----------------------------------------------------------------------------------------

    pub fn set_text(&mut self, id: Text3dId, text: &str) -> Result<(), String> {
        let mut error = String::new();
        if ffi::text3d_set_text(self.view.as_mut(), id.0, text, &mut error) { Ok(()) } else { Err(unknown_or(error)) }
    }

    pub fn set_font(&mut self, id: Text3dId, font: &FontRequest) -> Result<(), String> {
        let mut error = String::new();
        if ffi::text3d_set_font(self.view.as_mut(), id.0, &font.to_ffi(), &mut error) { Ok(()) } else { Err(unknown_or(error)) }
    }

    pub fn set_layout(&mut self, id: Text3dId, layout: Text3dLayout) -> bool {
        ffi::text3d_set_layout(self.view.as_mut(), id.0, &layout.to_ffi())
    }

    // -- Rendering. -------------------------------------------------------------------------------------------------------------------

    /// Whether 3D text is drawn at all.
    pub fn enabled(&self) -> bool {
        ffi::text3d_enabled(&self.view)
    }

    pub fn set_enabled(&mut self, enabled: bool) {
        ffi::text3d_set_enabled(self.view.as_mut(), enabled);
    }

    pub fn settings(&self) -> Text3dSettings {
        let raw = ffi::text3d_settings(&self.view);
        Text3dSettings {
            depth_test: raw.depth_test,
            max_glyphs: raw.max_glyphs,
            raster: match raw.raster {
                1 => RasterPreference::Sdf,
                2 => RasterPreference::Msdf,
                _ => RasterPreference::Auto,
            },
            min_em_px: raw.min_em_px,
        }
    }

    pub fn set_settings(&mut self, settings: Text3dSettings) {
        ffi::text3d_set_settings(
            self.view.as_mut(),
            &ffi::Text3dSettings {
                depth_test: settings.depth_test,
                max_glyphs: settings.max_glyphs,
                raster: settings.raster as u8,
                min_em_px: settings.min_em_px,
            },
        );
    }
}

fn unknown_or(error: String) -> String {
    if error.is_empty() { "no such 3D text".to_owned() } else { error }
}
