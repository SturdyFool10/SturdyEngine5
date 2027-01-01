//! Per-frame UI overlay: a Rust closure that builds one frame of the engine's Clay-style
//! immediate-mode UI, registered once with [`install_draw_hook`].
//!
//! ```no_run
//! use sturdy::ui::{self, Direction, ElementDesc, Sizing, TextStyle};
//!
//! ui::install_draw_hook(|ui| {
//!     let _root = ui.element(
//!         &ElementDesc::new().width(Sizing::Grow).height(Sizing::Grow).direction(Direction::TopToBottom),
//!     );
//!     ui.text("Hello, UI!", &TextStyle::default());
//! });
//! ```
//!
//! This module deliberately does not expose anything tied to `Renderer::UiOverlayHooks` GPU
//! plumbing (`prepare`/`draw` render callbacks) -- see `sturdy-sys/src/ui.rs`'s module doc comment
//! for why that surface isn't meant for a foreign caller at all. What is bound here is the
//! declarative element tree, 1:1 with `sturdy-sys`'s primitives: elements, text, images, svg,
//! scroll containers, focus, hover/click queries, and pointer/text-input state. Custom shaders, raw
//! stroke/fill/sector draws, and floating/docking are still out of scope -- see `sturdy-sys/src/ui.rs`'s
//! module doc comment for what a fuller binding would need.
//!
//! `install_draw_hook`'s closure runs once per frame automatically: `sturdy-sys`'s `shim.cpp`
//! calls `ui_run_frame` (which invokes it) and attaches the result to that frame's render
//! parameters from inside `RustGameLogic::request_render_frame`, so nothing further is required
//! beyond installing a hook here.

use core::pin::Pin;

use sturdy_sys::ui::{ffi, EngineView, UiDrawHandle};

use crate::assets::{Asset, RendererTextureHandle};
use cxx::UniquePtr;

macro_rules! setters {
    ($($(#[$m:meta])* $field:ident: $ty:ty),+ $(,)?) => {
        $(
            $(#[$m])*
            #[must_use]
            pub fn $field(mut self, value: $ty) -> Self {
                self.$field = value;
                self
            }
        )+
    };
}

/// How one axis of an [`ElementDesc`] is sized. Mirrors `SFT::UI::SizingAxis`'s discriminant (the
/// `min`/`max` clamp range `SizingAxis` also carries is left at the engine's defaults here -- add a
/// `min`/`max` field to `ElementDesc` in a follow-up pass if that turns out to matter).
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub enum Sizing {
    /// Shrinks to fit its content.
    #[default]
    Fit,
    /// Expands to fill whatever space its parent gives it.
    Grow,
    /// Exactly this many pixels.
    Fixed(f32),
    /// This fraction (0.0-1.0) of the parent's own size along this axis.
    Percent(f32),
}

impl Sizing {
    fn kind(self) -> ffi::UiSizing {
        match self {
            Self::Fit => ffi::UiSizing::Fit,
            Self::Grow => ffi::UiSizing::Grow,
            Self::Fixed(_) => ffi::UiSizing::Fixed,
            Self::Percent(_) => ffi::UiSizing::Percent,
        }
    }

    fn value(self) -> f32 {
        match self {
            Self::Fixed(v) | Self::Percent(v) => v,
            Self::Fit | Self::Grow => 0.0,
        }
    }
}

/// Layout direction for an [`ElementDesc`]'s children. Mirrors `SFT::UI::LayoutDirection`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
pub enum Direction {
    #[default]
    LeftToRight,
    TopToBottom,
}

impl From<Direction> for ffi::UiDirection {
    fn from(value: Direction) -> Self {
        match value {
            Direction::LeftToRight => ffi::UiDirection::LeftToRight,
            Direction::TopToBottom => ffi::UiDirection::TopToBottom,
        }
    }
}

/// Padding on each side of an [`ElementDesc`], in logical UI pixels.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Padding {
    pub left: u16,
    pub right: u16,
    pub top: u16,
    pub bottom: u16,
}

impl Padding {
    pub const fn all(value: u16) -> Self {
        Self { left: value, right: value, top: value, bottom: value }
    }

    pub const fn symmetric(horizontal: u16, vertical: u16) -> Self {
        Self { left: horizontal, right: horizontal, top: vertical, bottom: vertical }
    }
}

/// Which axes an [`ElementDesc`] clips its overflowing content on -- also what makes it scrollable
/// along that axis (a clipped axis with content bigger than the element accepts pointer-wheel
/// scroll and [`Ui::set_scroll_offset`]). Mirrors `SFT::UI::ClipConfig`.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Clip {
    pub horizontal: bool,
    pub vertical: bool,
    /// Also cut the overflow to the element's own rounded, bevelled, scooped or notched corners (CSS `overflow: hidden` with `border-radius`).
    /// Costs an off-screen pass for the element.
    pub follow_corners: bool,
    /// Cut the element and everything in it to this clip effect (`UiEffect::clip_circle`, `clip_polygon`, ...), whatever its shape.
    pub path: Option<crate::ui_effects::UiEffect>,
}

impl Clip {
    /// Clips (and makes scrollable) both axes -- the common "scroll container" shape.
    pub const fn both() -> Self {
        Self { horizontal: true, vertical: true, follow_corners: false, path: None }
    }

    pub const fn vertical() -> Self {
        Self { horizontal: false, vertical: true, follow_corners: false, path: None }
    }

    pub const fn horizontal() -> Self {
        Self { horizontal: true, vertical: false, follow_corners: false, path: None }
    }
}

/// Corner radii of an [`ElementDesc`]'s background, in logical UI pixels, one value per corner.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct CornerRadius {
    pub top_left: f32,
    pub top_right: f32,
    pub bottom_left: f32,
    pub bottom_right: f32,
}

impl CornerRadius {
    pub const fn all(radius: f32) -> Self {
        Self { top_left: radius, top_right: radius, bottom_left: radius, bottom_right: radius }
    }

    fn to_array(self) -> [f32; 4] {
        [self.top_left, self.top_right, self.bottom_left, self.bottom_right]
    }
}

/// Declares one layout box. Mirrors `SFT::UI::ElementDecl` (the subset `sturdy-sys` binds -- see
/// this module's doc comment for what's left out).
#[derive(Debug, Clone, PartialEq, Default)]
pub struct ElementDesc {
    /// Empty means "anonymous" -- [`Ui::hovered`]/[`Ui::clicked`] cannot target an anonymous
    /// element.
    pub id: String,
    pub width: Sizing,
    pub height: Sizing,
    /// Smallest width of a [`Sizing::Fit`] or [`Sizing::Grow`] element (CSS `min-width`), in pixels; 0 for no minimum. Ignored for
    /// `Fixed` and `Percent`.
    pub width_min: f32,
    /// Largest width of a `Fit` or `Grow` element (CSS `max-width`); 0 for no maximum.
    pub width_max: f32,
    /// Smallest height of a `Fit` or `Grow` element (CSS `min-height`); 0 for no minimum.
    pub height_min: f32,
    /// Largest height of a `Fit` or `Grow` element (CSS `max-height`); 0 for no maximum.
    pub height_max: f32,
    pub padding: Padding,
    /// Gap between children along `direction`.
    pub child_gap: u16,
    pub direction: Direction,
    /// Straight-alpha sRGB.
    pub background: glam::Vec4,
    pub corner_radius: CornerRadius,
    /// Which axes to clip (and thereby make scrollable). See [`Ui::scroll_metrics`]/
    /// [`Ui::set_scroll_offset`] to read/drive the resulting scroll position -- both are keyed by
    /// this element's `id`, so a scrollable element needs one.
    pub clip: Clip,
    /// How children are aligned within this element's box.
    pub align: ChildAlignment,
    pub border: Border,
    /// `Some` positions this element out of normal flow (tooltips, dropdowns, popovers).
    pub floating: Option<Floating>,
    /// Paint-order tiebreaker among overlapping elements; higher draws on top.
    pub z: i32,
    /// The element's width divided by its height; 0 leaves the shape to the sizing. With a width (a `Grow` column) the height follows,
    /// so a tile holds its shape before its image has loaded and nothing jumps when it does.
    pub aspect_ratio: f32,
    /// Cursor shown while hovering this element.
    pub cursor: Cursor,
    /// Shown in the engine's UI debug views; no effect on layout.
    pub debug_label: String,
    /// A shader effect on this element and everything inside it (blur, shadow, gradient, glass, a custom shader, ...). See
    /// [`crate::ui_effects`]. `None` draws it plainly.
    pub effect: Option<crate::ui_effects::UiEffect>,
    /// Facts about this element and everything inside it for the renderer to act on across the whole frame: a glow ([`ElementDesc::glow`]), or properties an application
    /// registered a handler for ([`ElementDesc::property`]). Up to four. Independent of `effect`: an element can have both. See [`crate::ui_effects::Property`].
    pub properties: Vec<crate::ui_effects::Property>,
    /// The profile of each corner; the corner's size is `corner_radius`. Round by default.
    pub corner_shape: crate::ui_effects::CornerShapes,
    /// A color and style per border edge (CSS `border-left-color`, `border-top-style`, ...); the widths come from `border`. `None`
    /// draws the single `border.color` solid border.
    pub border_edges: Option<crate::ui_effects::BorderEdges>,
    /// Edge-aware layout: grows the padding so children stay inside the element's rounded, bevelled, scooped or notched corners (the
    /// declared padding is a floor).
    pub inset_for_corners: bool,
}

/// How an image sits in its element's box (CSS `object-fit`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum ImageFit {
    /// Stretched to the box.
    #[default]
    Fill = 0,
    /// Scaled to fit inside, keeping its aspect ratio.
    Contain = 1,
    /// Scaled to cover the box, keeping its aspect ratio; the overflow is cropped.
    Cover = 2,
    /// Its own size, cropped to the box.
    None = 3,
    /// The smaller of `None` and `Contain`.
    ScaleDown = 4,
}

pub use ffi::UiAlignX as AlignX;
pub use ffi::UiAlignY as AlignY;
pub use ffi::UiAttachPoint as AttachPoint;
pub use ffi::UiCursor as Cursor;

/// Where an [`ElementDesc`]'s children sit inside it. Mirrors `SFT::UI::ChildAlignment`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct ChildAlignment {
    pub x: AlignX,
    pub y: AlignY,
}

impl ChildAlignment {
    pub const fn new(x: AlignX, y: AlignY) -> Self {
        Self { x, y }
    }

    pub const fn center() -> Self {
        Self { x: AlignX::Center, y: AlignY::Center }
    }
}

/// An [`ElementDesc`]'s border. Mirrors `SFT::UI::BorderStyle`; the default (zero width,
/// transparent) draws nothing.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Border {
    /// Straight-alpha sRGB.
    pub color: glam::Vec4,
    pub left: u16,
    pub right: u16,
    pub top: u16,
    pub bottom: u16,
    /// Divider lines drawn between child elements.
    pub between_children: u16,
}

impl Border {
    /// The same `width` on all four sides, no dividers.
    pub fn all(color: impl Into<glam::Vec4>, width: u16) -> Self {
        let color = color.into();
        Self { color, left: width, right: width, top: width, bottom: width, between_children: 0 }
    }
}

/// What a floating [`ElementDesc`] attaches to. Mirrors `SFT::UI::FloatingAttachTo` minus `None`
/// (expressed as `ElementDesc::floating: None` instead).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FloatTarget {
    /// The element it's declared inside.
    Parent,
    /// Any other element, by id (e.g. a dropdown anchored to its button).
    Element(String),
    /// The layout root (screen-space overlays).
    Root,
}

/// Out-of-flow positioning for an [`ElementDesc`]. Mirrors `SFT::UI::FloatingConfig`: this
/// element's `element_attach_point` is placed on the target's `parent_attach_point`, then shifted
/// by `offset`.
#[derive(Debug, Clone, PartialEq)]
pub struct Floating {
    pub attach_to: FloatTarget,
    pub element_attach_point: AttachPoint,
    pub parent_attach_point: AttachPoint,
    pub offset: glam::Vec2,
    pub z_index: i16,
    /// Whether it blocks pointer input to what's underneath.
    pub capture_pointer: bool,
    /// Clip to the target element's clip instead of drawing over everything. On by default for
    /// [`FloatTarget::Parent`], off for [`FloatTarget::Root`] and [`FloatTarget::Element`] (popups).
    pub clip_to_target: bool,
}

impl Floating {
    /// Defaults match `SFT::UI::FloatingConfig`: this element's top-left on the target's
    /// bottom-left (the "dropdown below its button" layout), capturing pointer input. A floating child attached to its
    /// parent is clipped to it like any other child; attached to the root or another element it is not.
    pub fn new(attach_to: FloatTarget) -> Self {
        let clip_to_target = matches!(attach_to, FloatTarget::Parent);
        Self {
            attach_to,
            element_attach_point: AttachPoint::LeftTop,
            parent_attach_point: AttachPoint::LeftBottom,
            offset: glam::Vec2::ZERO,
            z_index: 0,
            capture_pointer: true,
            clip_to_target,
        }
    }

    fn to_ffi(floating: Option<&Self>) -> ffi::UiFloating {
        let Some(f) = floating else {
            return ffi::UiFloating::default();
        };
        let (attach_to, parent_id) = match &f.attach_to {
            FloatTarget::Parent => (ffi::UiFloatingAttachTo::Parent, String::new()),
            FloatTarget::Element(id) => (ffi::UiFloatingAttachTo::ElementWithId, id.clone()),
            FloatTarget::Root => (ffi::UiFloatingAttachTo::Root, String::new()),
        };
        ffi::UiFloating {
            attach_to,
            parent_id,
            element_attach_point: f.element_attach_point,
            parent_attach_point: f.parent_attach_point,
            offset: f.offset.into(),
            z_index: f.z_index,
            capture_pointer: f.capture_pointer,
            clip_to_attached_parent: f.clip_to_target,
        }
    }
}

impl ElementDesc {
    pub fn new() -> Self {
        Self::default()
    }

    setters! {
        id: String,
        width: Sizing,
        height: Sizing,
        width_min: f32,
        width_max: f32,
        height_min: f32,
        height_max: f32,
        padding: Padding,
        child_gap: u16,
        direction: Direction,
        background: glam::Vec4,
        corner_radius: CornerRadius,
        clip: Clip,
        align: ChildAlignment,
        border: Border,
        floating: Option<Floating>,
        z: i32,
        cursor: Cursor,
        debug_label: String,
    }

    pub(crate) fn to_ffi(&self) -> ffi::UiElementDesc {
        ffi::UiElementDesc {
            id: self.id.clone(),
            width_kind: self.width.kind(),
            width_value: self.width.value(),
            height_kind: self.height.kind(),
            height_value: self.height.value(),
            width_min: self.width_min,
            width_max: self.width_max,
            height_min: self.height_min,
            height_max: self.height_max,
            padding_left: self.padding.left,
            padding_right: self.padding.right,
            padding_top: self.padding.top,
            padding_bottom: self.padding.bottom,
            child_gap: self.child_gap,
            direction: self.direction.into(),
            background: self.background.into(),
            corner_radius: [
                self.corner_radius.top_left,
                self.corner_radius.top_right,
                self.corner_radius.bottom_left,
                self.corner_radius.bottom_right,
            ],
            clip_horizontal: self.clip.horizontal,
            clip_vertical: self.clip.vertical,
            clip_follow_corners: self.clip.follow_corners,
            clip_path: self.clip.path.as_ref().map_or(0, |effect| effect.id()),
            align_x: self.align.x,
            align_y: self.align.y,
            border_color: self.border.color.into(),
            border_width: [
                self.border.left,
                self.border.right,
                self.border.top,
                self.border.bottom,
                self.border.between_children,
            ],
            effect: self.effect.as_ref().map_or(0, |effect| effect.id()),
            property_count: self.properties.len().min(4) as u32,
            property_ids: std::array::from_fn(|i| self.properties.get(i).map_or(0, |p| p.id)),
            property_weights: std::array::from_fn(|i| self.properties.get(i).map_or(0.0, |p| p.weight)),
            property_values: std::array::from_fn(|i| self.properties.get(i / 6).map_or(0.0, |p| p.values[i % 6])),
            corner_shape: self.corner_shape.to_array(),
            inset_for_corners: self.inset_for_corners,
            has_border_edges: self.border_edges.is_some(),
            border_edge_colors: self.border_edges.map_or([0.0; 16], |e| e.colors()),
            border_edge_styles: self.border_edges.map_or([0; 4], |e| e.styles()),
            floating: Floating::to_ffi(self.floating.as_ref()),
            z: self.z,
            aspect_ratio: self.aspect_ratio,
            cursor: self.cursor,
            debug_label: self.debug_label.clone(),
        }
    }
}

/// A text leaf's appearance. Mirrors `SFT::UI::TextStyle` (the subset `sturdy-sys` binds).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TextStyle {
    /// Straight-alpha sRGB.
    pub color: glam::Vec4,
    /// A font id previously registered with [`Ui::register_font`].
    pub font_id: u16,
    pub font_size: u16,
    /// Extra pixels between characters.
    pub letter_spacing: u16,
    /// Line height in pixels; 0 uses the font's own.
    pub line_height: u16,
    pub wrap: TextWrap,
    pub align: TextAlign,
    /// Underline, overline and line-through (CSS `text-decoration`).
    pub decoration: TextDecoration,
    /// A hard shadow under the text (CSS `text-shadow` without the blur). For a blurred one put the text in an element with a drop-shadow effect.
    pub shadow: Option<TextShadow>,
    /// Thickened glyphs, for a face with no bold of its own (a real bold face is picked with `font_id`).
    pub synthetic_bold: bool,
    /// Slanted glyphs, for a face with no italic of its own.
    pub synthetic_italic: bool,
}

/// CSS `text-decoration`.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct TextDecoration {
    pub underline: bool,
    pub overline: bool,
    pub line_through: bool,
    /// The line's color; the text's own when `None`.
    pub color: Option<glam::Vec4>,
    pub style: crate::ui_effects::BorderLineStyle,
    /// Pixels; 0 picks one from the font size.
    pub thickness: f32,
}

/// A hard text shadow: the text again under itself, moved by `offset` pixels, in `color`.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TextShadow {
    pub offset: glam::Vec2,
    pub color: glam::Vec4,
}

impl Default for TextShadow {
    fn default() -> Self {
        Self { offset: glam::vec2(1.0, 1.0), color: glam::vec4(0.0, 0.0, 0.0, 0.5) }
    }
}

/// Where an element is relative to what can be seen. See [`Ui::proximity`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Proximity {
    /// Not laid out last frame, so there is nothing to judge by.
    Unknown,
    /// Within the margin of the viewport (and container).
    Near,
    /// Farther than that.
    Far,
}

/// How a text leaf wraps.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum TextWrap {
    /// At word boundaries.
    #[default]
    Words,
    /// Only at explicit newlines.
    Newlines,
    /// Never: one line, however narrow its box.
    None,
    /// At word boundaries, and a word wider than the line (a URL, a path) is broken between characters so it fits.
    Anywhere,
}

/// Horizontal alignment of wrapped text within its element.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum TextAlign {
    #[default]
    Left,
    Center,
    Right,
}

impl Default for TextStyle {
    fn default() -> Self {
        Self {
            color: glam::Vec4::ONE,
            font_id: 0,
            font_size: 16,
            letter_spacing: 0,
            line_height: 0,
            wrap: TextWrap::Words,
            align: TextAlign::Left,
            decoration: TextDecoration::default(),
            shadow: None,
            synthetic_bold: false,
            synthetic_italic: false,
        }
    }
}

impl TextStyle {
    pub(crate) fn to_ffi(self) -> ffi::UiTextStyle {
        ffi::UiTextStyle {
            color: self.color.into(),
            font_id: self.font_id,
            font_size: self.font_size,
            letter_spacing: self.letter_spacing,
            line_height: self.line_height,
            wrap_mode: self.wrap as u8,
            alignment: self.align as u8,
            decoration_lines: u32::from(self.decoration.underline)
                | (u32::from(self.decoration.overline) << 1)
                | (u32::from(self.decoration.line_through) << 2),
            decoration_style: self.decoration.style as u32,
            decoration_thickness: self.decoration.thickness,
            has_decoration_color: self.decoration.color.is_some(),
            decoration_color: self.decoration.color.unwrap_or(glam::Vec4::W).into(),
            shadow_enabled: self.shadow.is_some(),
            shadow_offset: self.shadow.map_or([0.0; 2], |s| s.offset.into()),
            shadow_color: self.shadow.map_or([0.0; 4], |s| s.color.into()),
            synthetic_bold: self.synthetic_bold,
            synthetic_italic: self.synthetic_italic,
        }
    }
}

/// Read-only snapshot of the engine's UI pointer state for this tick, independent of whether a UI
/// frame is currently open. Mirrors `Engine::UiPointerState`.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct PointerState {
    pub position: glam::Vec2,
    pub down: bool,
    pub pressed_this_frame: bool,
    pub released_this_frame: bool,
    pub cancelled_this_frame: bool,
    /// Where the pointer went down, if a press is in progress (cleared on release/cancel).
    pub press_position: Option<glam::Vec2>,
    /// Which press of a run the press edge of this frame is (1 single, 2 double, 3 triple); 0 on any other frame. The engine
    /// counts presses that land close together in time and space, so an app needs no timer of its own for a double click.
    pub click_count: u8,
    pub scroll_delta: glam::Vec2,
    /// Something in the UI tree claimed the pointer this frame -- a game should not also react to
    /// it as world input.
    pub consumed: bool,
}

impl PointerState {
    /// The button went down this frame, however briefly: a press and release inside one frame still counts.
    pub fn pressed(&self) -> bool {
        self.pressed_this_frame
    }

    /// The press edge of this frame was a double (or later) click.
    pub fn double_clicked(&self) -> bool {
        self.pressed_this_frame && self.click_count >= 2
    }

    /// How far the pointer is from where the button went down, while it is held; `None` otherwise.
    pub fn drag_offset(&self) -> Option<glam::Vec2> {
        self.down.then_some(self.press_position).flatten().map(|start| self.position - start)
    }
}

impl From<ffi::UiPointerSnapshot> for PointerState {
    fn from(value: ffi::UiPointerSnapshot) -> Self {
        Self {
            position: value.position.into(),
            down: value.down,
            pressed_this_frame: value.pressed_this_frame,
            released_this_frame: value.released_this_frame,
            cancelled_this_frame: value.cancelled_this_frame,
            press_position: value.has_press_position.then_some(value.press_position.into()),
            click_count: value.click_count,
            scroll_delta: value.scroll_delta.into(),
            consumed: value.consumed,
        }
    }
}

/// Read-only snapshot of text typed / IME composition this tick. Mirrors `Engine::UiTextInputState`.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct TextInputState {
    /// Committed UTF-8 text typed this tick (after IME composition finishes, if any).
    pub typed_text: String,
    pub composing: bool,
    /// In-progress IME composition text; meaningful only while `composing`.
    pub composition_text: String,
}

impl From<ffi::UiTextInputSnapshot> for TextInputState {
    fn from(value: ffi::UiTextInputSnapshot) -> Self {
        Self { typed_text: value.typed_text, composing: value.composing, composition_text: value.composition_text }
    }
}

/// Handed to the closure installed with [`install_draw_hook`]; the only place the element/text
/// primitives below are meaningful (there is no UI layout open otherwise).
pub struct Ui<'a> {
    view: Pin<&'a mut EngineView>,
}

impl<'a> Ui<'a> {
    pub(crate) fn new(view: Pin<&'a mut EngineView>) -> Self {
        Self { view }
    }

    fn view_ref(&self) -> &EngineView {
        &self.view
    }

    /// For the widget layer (`crate::widgets`), which lives in its own module.
    pub(crate) fn view_pin(&mut self) -> Pin<&mut EngineView> {
        self.view.as_mut()
    }

    pub(crate) fn view_shared(&self) -> &EngineView {
        &self.view
    }

    /// The engine, from inside the UI hook. The hook runs on the same thread as `GameLogic::frame`, right after it,
    /// so everything `frame` may do is allowed here (window controls from a custom title bar, loading textures,
    /// requesting a redraw). Borrows the `Ui`; finish the engine calls before drawing more elements.
    pub fn engine(&mut self) -> crate::Engine<'_> {
        crate::Engine::new(self.view.as_mut())
    }

    /// Records that a widget call left an element open (a button's content scope), so the caller
    /// closes it with the returned guard.
    pub(crate) fn open_scope() -> ElementScope {
        ElementScope { open: true }
    }

    /// Loads a font file from `path` and registers it under `font_id`, for later use as
    /// [`TextStyle::font_id`]. Safe to call every frame (cheap once already registered) or just
    /// once at startup; returns `false` on read/parse failure.
    pub fn register_font(&mut self, path: &str, font_id: u16) -> bool {
        ffi::ui_register_font(self.view.as_mut(), path, font_id)
    }

    /// Registers, or replaces live, UI font `font_id` as a [`FontStack`]. See [`Engine::register_ui_font_stack`].
    pub fn register_font_stack(&mut self, font_id: u16, stack: &FontStack) -> Result<(), String> {
        register_font_stack(self.view.as_mut(), font_id, stack)
    }

    /// Forgets UI font `font_id`.
    pub fn unregister_font(&mut self, font_id: u16) {
        ffi::ui_unregister_font(self.view.as_mut(), font_id);
    }

    /// Registers, or replaces live, UI font `font_id` from the font manager. See [`Engine::register_ui_font_role`].
    pub fn register_font_role(&mut self, font_id: u16, request: &FontRequest) -> Result<RegisteredFont, String> {
        self.engine().register_ui_font_role(font_id, request)
    }

    /// A UI font id for one run of text, the same id for the same request. See [`Engine::ui_font`].
    pub fn font(&mut self, request: &FontRequest) -> Result<UiFont, String> {
        self.engine().ui_font(request)
    }

    /// Registers the regular, bold, italic and bold-italic faces of a family under `base_id..base_id + 4`. See [`Engine::register_ui_font_family`].
    pub fn register_font_family(&mut self, base_id: u16, request: &FontRequest) -> Result<FontFamilyIds, String> {
        self.engine().register_ui_font_family(base_id, request)
    }

    /// [`Ui::register_font_family`] with a weight per face. See [`Engine::register_ui_font_family_weighted`].
    pub fn register_font_family_weighted(&mut self, base_id: u16, request: &FontRequest, weights: &FontFamilyWeights) -> Result<FontFamilyIds, String> {
        self.engine().register_ui_font_family_weighted(base_id, request, weights)
    }

    /// Gives the embedded default UI font a colour emoji font and a fallback. See [`Engine::set_default_ui_font_fallbacks`].
    pub fn set_default_font_fallbacks(&mut self, emoji: Option<&'static [u8]>, fallback: Option<&'static [u8]>) -> Result<(), String> {
        self.engine().set_default_ui_font_fallbacks(emoji, fallback)
    }

    /// Opens a new element as a child of whichever element is currently open (the layout root, if
    /// none is). The returned [`ElementScope`] closes it again when dropped -- nest by keeping the
    /// scope alive across the calls that build its children.
    #[must_use = "dropping this immediately closes the element it just opened"]
    pub fn element(&mut self, desc: &ElementDesc) -> ElementScope {
        ElementScope { open: ffi::ui_begin_element(&desc.to_ffi()) }
    }

    /// Adds a text leaf as a child of the currently open element.
    pub fn text(&mut self, text: &str, style: &TextStyle) {
        ffi::ui_text(text, &style.to_ffi());
    }

    /// Whether the pointer was over the element with this id, as of the last finished frame.
    pub fn hovered(&self, id: &str) -> bool {
        ffi::ui_hovered(id)
    }

    /// Whether the element with this id was clicked this frame.
    pub fn clicked(&self, id: &str) -> bool {
        ffi::ui_clicked(id)
    }

    /// Pointer position in the current layout's coordinate space.
    pub fn pointer_position(&self) -> glam::Vec2 {
        ffi::ui_pointer_position().into()
    }

    /// Whether the pointer is currently held down.
    pub fn pointer_down(&self) -> bool {
        ffi::ui_pointer_is_down()
    }

    /// Read-only snapshot of the engine's UI pointer state for this tick.
    pub fn pointer_state(&self) -> PointerState {
        ffi::ui_pointer_state(self.view_ref()).into()
    }

    /// Read-only snapshot of text typed / IME composition this tick.
    pub fn text_input(&self) -> TextInputState {
        ffi::ui_text_input_state(self.view_ref()).into()
    }

    // Synthetic input. The engine feeds the pointer/text-input state from real window events every
    // frame; these let a caller inject input of its own (tests, replay, remote control). Injected
    // input is consumed by the next UI layout exactly like real input.

    /// Moves the UI pointer.
    pub fn set_pointer_position(&mut self, position: glam::Vec2) {
        ffi::ui_pointer_set_position(self.view.as_mut(), position.into());
    }

    /// Presses or releases the UI pointer button (sets the pressed/released transition flags).
    pub fn set_pointer_down(&mut self, down: bool) {
        ffi::ui_pointer_set_down(self.view.as_mut(), down);
    }

    /// Cancels an in-progress press.
    pub fn cancel_pointer(&mut self) {
        ffi::ui_pointer_cancel(self.view.as_mut());
    }

    /// Clears the per-frame pressed/released/cancelled flags.
    pub fn clear_pointer_transitions(&mut self) {
        ffi::ui_pointer_clear_transitions(self.view.as_mut());
    }

    /// Accumulates scroll wheel movement for the next layout.
    pub fn add_pointer_scroll_delta(&mut self, delta: glam::Vec2) {
        ffi::ui_pointer_add_scroll_delta(self.view.as_mut(), delta.into());
    }

    pub fn clear_pointer_scroll_delta(&mut self) {
        ffi::ui_pointer_clear_scroll_delta(self.view.as_mut());
    }

    /// Marks the pointer as claimed (or not) for this frame; see [`PointerState::consumed`].
    pub fn set_pointer_consumed(&mut self, consumed: bool) {
        ffi::ui_pointer_set_consumed(self.view.as_mut(), consumed);
    }

    /// Commits typed text, as if it arrived from the keyboard. Truncated to 31 bytes at a
    /// character boundary (the engine's text-input event buffer size).
    pub fn type_text(&mut self, text: &str) {
        ffi::ui_text_input_apply_text(self.view.as_mut(), text);
    }

    /// Sets IME composition text (up to 511 bytes); empty text ends the composition. `cursor` and
    /// `selection_length` are in the IME's own units.
    pub fn set_composition(&mut self, text: &str, cursor: i32, selection_length: i32) {
        ffi::ui_text_input_apply_composition(self.view.as_mut(), text, cursor, selection_length);
    }

    /// Feeds one key transition to the text-edit state machine (arrows, Backspace, Ctrl+A/C/X/V, ...).
    pub fn send_edit_key(&mut self, key: crate::Key, pressed: bool, repeat: bool) {
        ffi::ui_text_input_apply_key(self.view.as_mut(), key as i32, pressed, repeat);
    }

    pub fn clear_text_input_transitions(&mut self) {
        ffi::ui_text_input_clear_transitions(self.view.as_mut());
    }

    /// Adds an image leaf as a child of the currently open element, sized/positioned by `desc`
    /// same as [`Ui::element`]. `texture` comes from
    /// [`crate::assets::Assets::texture_handle`] on a texture asset already loaded through
    /// [`crate::assets::Assets`].
    ///
    /// `desc.corner_radius` clips the image to rounded corners. A non-transparent `desc.background` tints it
    /// (multiplies the pixels, so a white SVG icon takes any color), and the tint's alpha scales the image's opacity.
    pub fn image(&mut self, desc: &ElementDesc, texture: RendererTextureHandle) {
        ffi::ui_image(&desc.to_ffi(), ffi::UiTexture { value: texture.0 });
    }

    /// [`Ui::image`] with an explicit filter: [`ImageSampling::Nearest`] keeps pixel art (skins, item icons) crisp
    /// when scaled up.
    /// Draws an image the way CSS `object-fit` / `object-position` would: scaled and placed in the element's box as `fit` says, cropped to it
    /// where it overflows. `intrinsic_size` is the image's own size in layout units; an unknown size (zero) fills the box.
    pub fn image_fitted(
        &mut self,
        desc: &ElementDesc,
        texture: RendererTextureHandle,
        sampling: ImageSampling,
        fit: ImageFit,
        position: glam::Vec2,
        intrinsic_size: glam::Vec2,
    ) {
        ffi::ui_image_fitted(
            &desc.to_ffi(),
            ffi::UiTexture { value: texture.0 },
            sampling == ImageSampling::Nearest,
            fit as u8,
            position.into(),
            intrinsic_size.into(),
        );
    }

    pub fn image_sampled(&mut self, desc: &ElementDesc, texture: RendererTextureHandle, sampling: ImageSampling) {
        ffi::ui_image_sampled(&desc.to_ffi(), ffi::UiTexture { value: texture.0 }, sampling == ImageSampling::Nearest);
    }

    /// Loads an SVG file for drawing, rendered at `target_px` (its largest dimension, in logical UI pixels). The handle
    /// belongs to an SVG texture asset ([`crate::assets::Assets::load_svg`]) that is the same for a file whatever size is
    /// asked for and never becomes invalid: asking for a larger `target_px` re-rasterizes it in place, so handles already
    /// in use start showing the sharper raster. Pass the result to [`Ui::svg`] to draw it.
    pub fn load_svg(&mut self, path: &str, target_px: f32) -> Result<RendererTextureHandle, String> {
        let out = ffi::ui_load_svg(self.view.as_mut(), path, target_px);
        if out.ok {
            Ok(RendererTextureHandle(out.texture.value))
        } else {
            Err(out.message)
        }
    }

    /// [`Ui::load_svg`] for SVG text the application holds: nothing is read from or written to the filesystem. `name`
    /// identifies the icon (the same name is the same asset; the text of the first call is kept and used whenever its
    /// raster is made again), so an app that generates its icons (a tinted or rotated copy) just passes the text.
    pub fn load_svg_data(&mut self, name: &str, svg: &[u8], target_px: f32) -> Result<RendererTextureHandle, String> {
        let out = ffi::ui_load_svg_data(self.view.as_mut(), name, svg, target_px);
        if out.ok {
            Ok(RendererTextureHandle(out.texture.value))
        } else {
            Err(out.message)
        }
    }

    /// Sets what SVG sizes are multiplied by before they are rasterized: the UI scale times any anti-aliasing supersampling. Call it
    /// whenever either changes (or every frame; an unchanged value is free) and rasters re-size once to the new value, so no manual
    /// [`Ui::clear_svg_cache`] is needed. With the default of 1 the caller multiplies the scale into the sizes it asks for.
    pub fn set_svg_raster_scale(&mut self, scale: f32) {
        ffi::ui_set_svg_raster_scale(self.view.as_mut(), scale);
    }

    /// Starts a new sizing epoch for SVGs: the next [`Ui::load_svg`] of each file sets its raster to exactly the size
    /// then asked for, shrinking it if need be, instead of only ever growing. Use it when the sizes you draw icons at
    /// changed for good (a UI-scale or anti-aliasing setting): anti-aliasing is just rasterizing at a multiple of the
    /// drawn size, so pass `target_px * supersample` to [`Ui::load_svg`] and draw it at `target_px`. Nothing is
    /// unloaded and no handle becomes invalid; icons are never missing for a frame.
    pub fn clear_svg_cache(&mut self) {
        ffi::ui_clear_svg_cache(self.view.as_mut());
    }

    /// Adds an SVG leaf (from [`Ui::load_svg`]) as a child of the currently open element, same
    /// shape as [`Ui::image`].
    pub fn svg(&mut self, desc: &ElementDesc, texture: RendererTextureHandle) {
        ffi::ui_svg(&desc.to_ffi(), ffi::UiTexture { value: texture.0 });
    }

    /// [`Ui::image`] for a texture *asset*: the asset is resolved to its renderer texture as the element is added, so
    /// whatever the asset manager does behind it (a progressive load sharpening, an SVG re-rasterized, the pixels
    /// replaced) shows up without the caller doing anything. A stale or non-texture asset leaves an empty element of the
    /// same size, so the layout does not move.
    pub fn image_asset(&mut self, desc: &ElementDesc, asset: Asset) {
        match self.engine().assets().texture_handle(asset) {
            Ok(texture) => self.image(desc, texture),
            Err(_) => drop(self.element(desc)),
        }
    }

    /// [`Ui::image_asset`] with an explicit filter; see [`Ui::image_sampled`].
    pub fn image_asset_sampled(&mut self, desc: &ElementDesc, asset: Asset, sampling: ImageSampling) {
        match self.engine().assets().texture_handle(asset) {
            Ok(texture) => self.image_sampled(desc, texture, sampling),
            Err(_) => drop(self.element(desc)),
        }
    }

    /// [`Ui::svg`] for an SVG texture asset from [`crate::assets::Assets::load_svg`]; see [`Ui::image_asset`].
    pub fn svg_asset(&mut self, desc: &ElementDesc, asset: Asset) {
        match self.engine().assets().texture_handle(asset) {
            Ok(texture) => self.svg(desc, texture),
            Err(_) => drop(self.element(desc)),
        }
    }

    /// Size of `content` wrapped to `max_width` the way the layout will wrap it (`style.wrap`, `TextWrap::Anywhere` included), known
    /// this frame: size a tooltip or a fitted label without waiting a frame for its layout.
    pub fn measure_text_wrapped(&self, style: &TextStyle, content: &str, max_width: f32) -> glam::Vec2 {
        ffi::ui_measure_text_wrapped(&style.to_ffi(), content, max_width).into()
    }

    /// The element `id` was not laid out last frame: it is appearing, or coming back after a frame it was not drawn. Ask while
    /// declaring it, to restart an animation or to treat the opening click as already handled.
    pub fn is_new(&self, id: &str) -> bool {
        ffi::ui_is_new(id)
    }

    /// How close the element `id` is to being seen, for lazy work: within `margin` layout pixels of the viewport and, when
    /// `container_id` is `Some` (a scroll area or any clipping element), of that container's bounds, from last frame's layout. A gallery
    /// tile asks with its list's id and a margin of a screen's worth, and loads only the tiles that are [`Proximity::Near`].
    pub fn proximity(&self, id: &str, margin: f32, container_id: Option<&str>) -> Proximity {
        match ffi::ui_proximity(id, margin, container_id.unwrap_or("")) {
            1 => Proximity::Near,
            2 => Proximity::Far,
            _ => Proximity::Unknown,
        }
    }

    /// Keeps the scroll container `id` pinned to its end while its content grows (a chat log, a console), until the user scrolls
    /// away from the end; scrolling back to the end pins it again. Replaces counting frames and retrying a jump to the bottom. When
    /// the pin moved something, [`Ui::take_relayout_request`] says one more frame is worth drawing.
    pub fn set_scroll_follow_end(&self, id: &str, follow: bool) {
        ffi::ui_set_scroll_follow_end(id, follow);
    }

    /// A scroll pin moved an offset since this was last asked: draw one more frame. Clears itself.
    pub fn take_relayout_request(&self) -> bool {
        ffi::ui_take_relayout_request()
    }

    /// Runs the draw hook twice per frame when `passes` is 2 (the default is 1): once to measure, once against that layout, so
    /// [`Ui::element_bounds`], [`Ui::place_popover`], [`Ui::is_new`] and fitted labels are this frame's rather than last frame's. The
    /// hook must then be safe to run twice: take input (typed text, one-shot events) only when [`Ui::layout_pass`] is 0. The pointer's
    /// press/release/scroll edges and typed text already belong to run 0; time advances once.
    pub fn set_layout_passes(&self, passes: u8) {
        ffi::ui_set_layout_passes(passes);
    }

    /// Which run of the draw hook this is: 0 the first (or the only), 1 the second of a two-pass frame.
    pub fn layout_pass(&self) -> u8 {
        ffi::ui_layout_pass()
    }

    /// Natural single-line size (width, height) of `content` drawn with `style`, in layout pixels, before any
    /// wrapping. Works at any point inside the draw hook, so a widget can size itself or decide to truncate before
    /// laying out. Zero for empty text.
    pub fn measure_text(&self, style: &TextStyle, content: &str) -> glam::Vec2 {
        ffi::ui_measure_text(&style.to_ffi(), content).into()
    }

    /// `content` shortened with an ellipsis (`…`) so it is no wider than `max_width` pixels when drawn with `style`;
    /// unchanged when it already fits. Cuts on character boundaries.
    pub fn ellipsize(&self, style: &TextStyle, content: &str, max_width: f32) -> String {
        // One call into the engine, which searches on its side, instead of a round trip per candidate length.
        ffi::ui_ellipsize(&style.to_ffi(), content, max_width)
    }

    /// Byte offset into `content` of the character boundary nearest `local_x` pixels from the left
    /// edge of the text when drawn with `style` (caret placement, text picking).
    pub fn hit_test_text(&self, style: &TextStyle, content: &str, local_x: f32) -> usize {
        ffi::ui_hit_test_text(&style.to_ffi(), content, local_x)
    }

    /// Position and size (layout pixels) of the element with this id, as of the last finished
    /// layout. Useful for aiming synthetic input at a widget or placing a popup next to it.
    pub fn element_bounds(&self, id: &str) -> Option<(glam::Vec2, glam::Vec2)> {
        let b = ffi::ui_element_bounds(id);
        b.found.then(|| (glam::Vec2::from(b.position), glam::Vec2::from(b.size)))
    }

    /// Whether a pointer press landed outside the element with this id (click-away dismissal).
    pub fn clicked_outside(&self, id: &str) -> bool {
        ffi::ui_clicked_outside(id)
    }

    /// Whether the pointer is over any element.
    pub fn pointer_over_any(&self) -> bool {
        ffi::ui_pointer_over_any()
    }

    /// Claims the pointer for the element (for drag gestures); `false` if another element holds it.
    pub fn try_capture_pointer(&mut self, id: &str) -> bool {
        ffi::ui_try_capture_pointer(id)
    }

    pub fn has_pointer_capture(&self, id: &str) -> bool {
        ffi::ui_has_pointer_capture(id)
    }

    pub fn pointer_captured(&self) -> bool {
        ffi::ui_pointer_captured()
    }

    pub fn release_pointer(&mut self, id: &str) {
        ffi::ui_release_pointer(id);
    }

    /// Scrolls container `container_id` so `target_id` becomes visible.
    pub fn scroll_into_view(&mut self, container_id: &str, target_id: &str) -> bool {
        ffi::ui_scroll_into_view(container_id, target_id)
    }

    /// The current layout viewport in pixels.
    pub fn viewport_size(&self) -> glam::Vec2 {
        glam::Vec2::from(ffi::ui_viewport_size())
    }

    /// Gives keyboard/text-input focus to the element with this id (it need not be open right now
    /// -- focus is looked up by id again each frame).
    pub fn focus(&mut self, id: &str) {
        ffi::ui_focus(id);
    }

    /// Whether the element with this id currently has focus.
    pub fn has_focus(&self, id: &str) -> bool {
        ffi::ui_has_focus(id)
    }

    /// Whether *any* element currently has focus.
    pub fn focused(&self) -> bool {
        ffi::ui_focused()
    }

    /// Clears focus if the element with this id currently has it (a no-op otherwise).
    pub fn clear_focus(&mut self, id: &str) {
        ffi::ui_clear_focus(id);
    }

    /// Scroll state of the clipped ([`Clip::horizontal`]/[`Clip::vertical`]) element with this id,
    /// as of the last finished frame. `None` if no such element was part of that frame.
    pub fn scroll_metrics(&self, container_id: &str) -> Option<ScrollMetrics> {
        let metrics = ffi::ui_scroll_metrics(container_id);
        metrics.found.then(|| ScrollMetrics {
            offset: metrics.offset.into(),
            content_size: metrics.content_size.into(),
            container_size: metrics.container_size.into(),
            horizontal: metrics.horizontal,
            vertical: metrics.vertical,
        })
    }

    /// Sets the scroll offset of the clipped element with this id, clamped to its content size
    /// same as a real scroll gesture would be. Returns `false` if no such element was part of the
    /// last finished frame. Takes effect on the *next* finished frame's `scroll_metrics`/rendering.
    pub fn set_scroll_offset(&mut self, container_id: &str, offset: impl Into<glam::Vec2>) -> bool {
        ffi::ui_set_scroll_offset(container_id, offset.into().into())
    }

    /// Draws anti-aliased polylines as one leaf element sized/positioned by `desc`. Every path's
    /// points are element-local (relative to its top-left) and share its bounding box, scissor,
    /// and paint order -- e.g. a chart's axes, gridlines, and every data series in one call.
    pub fn stroke_paths(&mut self, desc: &ElementDesc, paths: &[StrokePath]) -> bool {
        let converted: Vec<ffi::UiStrokePath> = paths.iter().map(StrokePath::to_ffi).collect();
        ffi::ui_stroke_paths(&desc.to_ffi(), &converted)
    }

    /// Convenience over [`Ui::stroke_paths`] for a single polyline.
    pub fn stroke_polyline(&mut self, desc: &ElementDesc, points: &[glam::Vec2], style: StrokeStyle) -> bool {
        self.stroke_paths(desc, &[StrokePath { points: points.to_vec(), style }])
    }

    /// Draws one polyline whose color is `gradient` (along or across the stroke, any number of stops) instead of `style.color`.
    /// Returns `false` for a gradient with no stops.
    pub fn stroke_gradient_polyline(
        &mut self,
        desc: &ElementDesc,
        points: &[glam::Vec2],
        style: StrokeStyle,
        gradient: &StrokeGradient,
    ) -> bool {
        let path = StrokePath { points: points.to_vec(), style }.to_ffi();
        ffi::ui_stroke_gradient_path(&desc.to_ffi(), &path, &gradient.to_ffi())
    }

    /// Draws filled (optionally rounded) rects as one leaf element; positions are element-local.
    pub fn fill_quads(&mut self, desc: &ElementDesc, quads: &[FillQuad]) -> bool {
        let converted: Vec<ffi::UiFillQuad> = quads.iter().map(|q| q.to_ffi()).collect();
        ffi::ui_fill_quads(&desc.to_ffi(), &converted)
    }

    /// Draws annular sectors ("pie slices") as one leaf element; centers are element-local.
    pub fn fill_sectors(&mut self, desc: &ElementDesc, sectors: &[Sector]) -> bool {
        let converted: Vec<ffi::UiSector> = sectors.iter().map(|s| s.to_ffi()).collect();
        ffi::ui_fill_sectors(&desc.to_ffi(), &converted)
    }

    /// Opens an element whose background is drawn by a caller-supplied Slang shader instead of
    /// the built-in rect pipeline. Children may be added; the returned scope closes it on drop,
    /// same as [`Ui::element`]. See [`CustomShader`] for the shader contract.
    #[must_use = "dropping this immediately closes the element it just opened"]
    pub fn custom_element(&mut self, desc: &ElementDesc, shader: &CustomShader) -> ElementScope {
        ElementScope { open: ffi::ui_begin_custom_element(&desc.to_ffi(), &shader.to_ffi()) }
    }

    /// Draws a chart (line/area/bar/scatter/pie, with axes, gridlines, ticks, and a legend) as one
    /// leaf element sized/positioned by `desc`. For a rolling series, keep a `VecDeque` and copy it
    /// into [`GraphSeries::x`]/`y` each frame.
    ///
    /// `desc.id` must be non-empty and stable across frames: the widget sizes its plot from the
    /// element's bounds in the *previous* finished frame (`SFT::UI::Context::element_bounds`), so it
    /// returns `false` and draws nothing for an anonymous element, and on the first frame a given
    /// id appears.
    pub fn graph(&mut self, desc: &ElementDesc, graph: &GraphDesc) -> bool {
        ffi::ui_graph(&desc.to_ffi(), &graph.to_ffi())
    }

    /// Draws a polyline (element-local points) through a caller-supplied shader instead of the
    /// built-in stroke pipeline. One draw per segment, so meant for a handful of stylized lines,
    /// not bulk charting (use [`Ui::stroke_paths`] for that).
    pub fn stroke_custom(
        &mut self,
        desc: &ElementDesc,
        points: &[glam::Vec2],
        half_width: f32,
        feather_px: f32,
        shader: &CustomShader,
    ) -> bool {
        let flat: Vec<f32> = points.iter().flat_map(|p| [p.x, p.y]).collect();
        ffi::ui_stroke_custom(&desc.to_ffi(), &flat, half_width, feather_px, &shader.to_ffi())
    }
}

/// Chart kind for [`GraphDesc::graph_type`].
pub use ffi::UiGraphType as GraphType;
/// How multiple bar series share a category, for [`GraphDesc::bar_stack_mode`].
pub use ffi::UiBarStackMode as BarStackMode;
/// Axis scale for [`GraphAxis::scale`].
pub use ffi::UiScaleKind as ScaleKind;

/// One chart axis. Defaults match `SFT::UI::AxisConfig` (linear, autoscaled with 5% padding, ~6
/// ticks, gridlines on). Custom scale transforms and tick-label formatters (C++ `std::function`s)
/// aren't available through this binding.
#[derive(Debug, Clone, PartialEq)]
pub struct GraphAxis {
    pub scale: ScaleKind,
    pub log_base: f64,
    pub symlog_linear_threshold: f64,
    /// `None` autoscales from the data.
    pub min: Option<f64>,
    pub max: Option<f64>,
    pub autoscale_padding_percent: f32,
    pub target_tick_count: u32,
    pub show_gridlines: bool,
    pub show_minor_gridlines: bool,
    pub axis_color: glam::Vec4,
    pub gridline_color: glam::Vec4,
    pub minor_gridline_color: glam::Vec4,
    pub title: String,
    /// Categorical axes label ticks with `categories` instead of numbers (bar charts).
    pub is_categorical: bool,
    pub categories: Vec<String>,
}

impl Default for GraphAxis {
    fn default() -> Self {
        Self {
            scale: ScaleKind::Linear,
            log_base: 10.0,
            symlog_linear_threshold: 1.0,
            min: None,
            max: None,
            autoscale_padding_percent: 0.05,
            target_tick_count: 6,
            show_gridlines: true,
            show_minor_gridlines: false,
            axis_color: glam::vec4(0.45, 0.47, 0.53, 1.0),
            gridline_color: glam::vec4(1.0, 1.0, 1.0, 0.06),
            minor_gridline_color: glam::vec4(1.0, 1.0, 1.0, 0.03),
            title: String::new(),
            is_categorical: false,
            categories: Vec::new(),
        }
    }
}

impl GraphAxis {
    fn to_ffi(&self) -> ffi::UiGraphAxis {
        ffi::UiGraphAxis {
            scale: self.scale,
            log_base: self.log_base,
            symlog_linear_threshold: self.symlog_linear_threshold,
            has_min: self.min.is_some(),
            min: self.min.unwrap_or(0.0),
            has_max: self.max.is_some(),
            max: self.max.unwrap_or(0.0),
            autoscale_padding_percent: self.autoscale_padding_percent,
            target_tick_count: self.target_tick_count,
            show_gridlines: self.show_gridlines,
            show_minor_gridlines: self.show_minor_gridlines,
            axis_color: self.axis_color.into(),
            gridline_color: self.gridline_color.into(),
            minor_gridline_color: self.minor_gridline_color.into(),
            title: self.title.clone(),
            is_categorical: self.is_categorical,
            categories: self.categories.clone(),
        }
    }
}

/// One data series. `x` and `y` must be the same length. Defaults match `SFT::UI::SeriesRef`.
#[derive(Debug, Clone, PartialEq)]
pub struct GraphSeries {
    pub name: String,
    pub x: Vec<f64>,
    pub y: Vec<f64>,
    pub color: glam::Vec4,
    pub line_width: f32,
    pub feather_px: f32,
    pub area_fill_opacity: f32,
    /// `> 0` draws a dot at each point (and is the dot size for scatter plots).
    pub marker_radius: f32,
    pub glow_intensity: f32,
}

impl Default for GraphSeries {
    fn default() -> Self {
        Self {
            name: String::new(),
            x: Vec::new(),
            y: Vec::new(),
            color: glam::vec4(0.4, 0.7, 1.0, 1.0),
            line_width: 2.0,
            feather_px: 1.0,
            area_fill_opacity: 0.35,
            marker_radius: 0.0,
            glow_intensity: 0.0,
        }
    }
}

/// One slice of a [`GraphType::Pie`] chart.
#[derive(Debug, Clone, PartialEq)]
pub struct PieSlice {
    pub name: String,
    pub value: f64,
    pub color: glam::Vec4,
}

/// A chart for [`Ui::graph`]. Defaults match `SFT::UI::GraphDesc`.
#[derive(Debug, Clone, PartialEq)]
pub struct GraphDesc {
    pub graph_type: GraphType,
    pub x_axis: GraphAxis,
    pub y_axis: GraphAxis,
    pub series: Vec<GraphSeries>,
    pub bar_stack_mode: BarStackMode,
    pub bar_group_gap_fraction: f32,
    pub bar_series_gap_fraction: f32,
    pub pie_slices: Vec<PieSlice>,
    /// `0` is a full pie; `0.5` a donut with a hole half the radius.
    pub pie_hole_ratio: f32,
    pub pie_start_angle_degrees: f32,
    pub pie_gap_degrees: f32,
    pub pie_feather_px: f32,
    pub background: glam::Vec4,
    pub corner_radius: CornerRadius,
    pub axis_margin_left: f32,
    pub axis_margin_bottom: f32,
    pub axis_margin_top: f32,
    pub axis_margin_right: f32,
    pub font_id: u16,
    pub label_font_size: u16,
    pub title_font_size: u16,
    pub show_legend: bool,
}

impl Default for GraphDesc {
    fn default() -> Self {
        Self {
            graph_type: GraphType::Line,
            x_axis: GraphAxis::default(),
            y_axis: GraphAxis::default(),
            series: Vec::new(),
            bar_stack_mode: BarStackMode::Grouped,
            bar_group_gap_fraction: 0.2,
            bar_series_gap_fraction: 0.08,
            pie_slices: Vec::new(),
            pie_hole_ratio: 0.0,
            pie_start_angle_degrees: -90.0,
            pie_gap_degrees: 0.0,
            pie_feather_px: 1.0,
            background: glam::vec4(0.07, 0.08, 0.1, 1.0),
            corner_radius: CornerRadius::all(6.0),
            axis_margin_left: 48.0,
            axis_margin_bottom: 24.0,
            axis_margin_top: 10.0,
            axis_margin_right: 10.0,
            font_id: 0,
            label_font_size: 11,
            title_font_size: 12,
            show_legend: true,
        }
    }
}

impl GraphDesc {
    fn to_ffi(&self) -> ffi::UiGraphDesc {
        ffi::UiGraphDesc {
            graph_type: self.graph_type,
            x_axis: self.x_axis.to_ffi(),
            y_axis: self.y_axis.to_ffi(),
            series: self
                .series
                .iter()
                .map(|s| ffi::UiGraphSeries {
                    name: s.name.clone(),
                    x: s.x.clone(),
                    y: s.y.clone(),
                    color: s.color.into(),
                    line_width: s.line_width,
                    feather_px: s.feather_px,
                    area_fill_opacity: s.area_fill_opacity,
                    marker_radius: s.marker_radius,
                    glow_intensity: s.glow_intensity,
                })
                .collect(),
            bar_stack_mode: self.bar_stack_mode,
            bar_group_gap_fraction: self.bar_group_gap_fraction,
            bar_series_gap_fraction: self.bar_series_gap_fraction,
            pie_slices: self
                .pie_slices
                .iter()
                .map(|p| ffi::UiPieSlice { name: p.name.clone(), value: p.value, color: p.color.into() })
                .collect(),
            pie_hole_ratio: self.pie_hole_ratio,
            pie_start_angle_degrees: self.pie_start_angle_degrees,
            pie_gap_degrees: self.pie_gap_degrees,
            pie_feather_px: self.pie_feather_px,
            background: self.background.into(),
            corner_radius: self.corner_radius.to_array(),
            axis_margins: [self.axis_margin_left, self.axis_margin_bottom, self.axis_margin_top, self.axis_margin_right],
            font_id: self.font_id,
            label_font_size: self.label_font_size,
            title_font_size: self.title_font_size,
            show_legend: self.show_legend,
        }
    }
}

/// Line-end shape for [`StrokeStyle::cap`].
pub use ffi::UiStrokeCap as StrokeCap;
/// Corner shape for [`StrokeStyle::join`].
pub use ffi::UiStrokeJoin as StrokeJoin;

/// How a [`StrokePath`] is drawn. Defaults match `SFT::UI::StrokeStyle` (1 px solid black, round
/// caps/joins). `dash_length == 0` means solid.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct StrokeStyle {
    /// Straight-alpha sRGB.
    pub color: glam::Vec4,
    pub width: f32,
    pub feather_px: f32,
    pub dash_length: f32,
    pub dash_gap: f32,
    pub cap: StrokeCap,
    pub join: StrokeJoin,
    pub snap_to_pixel_grid: bool,
    pub glow_intensity: f32,
}

impl Default for StrokeStyle {
    fn default() -> Self {
        Self {
            color: glam::vec4(0.0, 0.0, 0.0, 1.0),
            width: 1.0,
            feather_px: 0.0,
            dash_length: 0.0,
            dash_gap: 0.0,
            cap: StrokeCap::Round,
            join: StrokeJoin::Round,
            snap_to_pixel_grid: false,
            glow_intensity: 0.0,
        }
    }
}

impl StrokeStyle {
    fn to_ffi(self) -> ffi::UiStrokeStyle {
        ffi::UiStrokeStyle {
            color: self.color.into(),
            width: self.width,
            feather_px: self.feather_px,
            dash_length: self.dash_length,
            dash_gap: self.dash_gap,
            cap: self.cap,
            join: self.join,
            snap_to_pixel_grid: self.snap_to_pixel_grid,
            glow_intensity: self.glow_intensity,
        }
    }
}

/// Where a [`StrokeGradient`] runs.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum StrokeGradientMode {
    /// Down the path's own length (a fading tail, a progress ring).
    #[default]
    Along,
    /// From the stroke's left edge to its right edge, relative to the direction of travel (tubes, neon lines).
    Across,
}

/// A color ramp for [`Ui::stroke_gradient_polyline`]: any number of stops, mixed in `interpolation`.
#[derive(Debug, Clone, PartialEq)]
pub struct StrokeGradient {
    pub mode: StrokeGradientMode,
    /// `(color, position)`: straight alpha, components in `space`; position 0..1 along the ramp.
    pub stops: Vec<(glam::Vec4, f32)>,
    /// The space the stop colors are written in (and, with `interpolation`, mixed in).
    pub space: crate::ui_effects::ColorSpace,
    pub interpolation: crate::ui_effects::Interpolation,
    /// `Along`: the arc length in pixels the ramp spans; 0 = the whole path.
    pub length_px: f32,
    /// `Along`: start the ramp over when it reaches 1, instead of holding the last color.
    pub repeat: bool,
}

impl StrokeGradient {
    /// Stops written in sRGB, mixed in Oklab, spanning the whole path.
    pub fn new(mode: StrokeGradientMode, stops: Vec<(glam::Vec4, f32)>) -> Self {
        Self {
            mode,
            stops,
            space: crate::ui_effects::ColorSpace::Srgb,
            interpolation: crate::ui_effects::Interpolation::default(),
            length_px: 0.0,
            repeat: false,
        }
    }

    fn to_ffi(&self) -> ffi::UiStrokeGradient {
        ffi::UiStrokeGradient {
            mode: if self.mode == StrokeGradientMode::Along { 1 } else { 2 },
            colors: self.stops.iter().flat_map(|(c, _)| [c.x, c.y, c.z, c.w]).collect(),
            positions: self.stops.iter().map(|(_, p)| *p).collect(),
            space: self.space as u32,
            interpolation_space: self.interpolation.space as u32,
            hue: self.interpolation.hue as u32,
            length_px: self.length_px,
            repeat: self.repeat,
        }
    }
}

/// One polyline for [`Ui::stroke_paths`]; `points` are element-local.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct StrokePath {
    pub points: Vec<glam::Vec2>,
    pub style: StrokeStyle,
}

impl StrokePath {
    fn to_ffi(&self) -> ffi::UiStrokePath {
        ffi::UiStrokePath { points: self.points.iter().flat_map(|p| [p.x, p.y]).collect(), style: self.style.to_ffi() }
    }
}

/// One filled rect for [`Ui::fill_quads`]; `position`/`size` are element-local.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct FillQuad {
    pub position: glam::Vec2,
    pub size: glam::Vec2,
    /// Straight-alpha sRGB.
    pub color: glam::Vec4,
    pub corner_radius: CornerRadius,
}

impl FillQuad {
    fn to_ffi(self) -> ffi::UiFillQuad {
        ffi::UiFillQuad {
            position: self.position.into(),
            size: self.size.into(),
            color: self.color.into(),
            corner_radius: self.corner_radius.to_array(),
        }
    }
}

/// One annular sector ("pie slice") for [`Ui::fill_sectors`]; `center` is element-local, angles in
/// radians. `inner_radius = 0` gives a plain pie wedge.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Sector {
    pub center: glam::Vec2,
    pub inner_radius: f32,
    pub outer_radius: f32,
    pub start_angle: f32,
    pub end_angle: f32,
    /// Straight-alpha sRGB.
    pub color: glam::Vec4,
    pub feather_px: f32,
}

impl Default for Sector {
    fn default() -> Self {
        Self {
            center: glam::Vec2::ZERO,
            inner_radius: 0.0,
            outer_radius: 1.0,
            start_angle: 0.0,
            end_angle: 0.0,
            color: glam::Vec4::ONE,
            feather_px: 1.0,
        }
    }
}

impl Sector {
    fn to_ffi(self) -> ffi::UiSector {
        ffi::UiSector {
            center: self.center.into(),
            inner_radius: self.inner_radius,
            outer_radius: self.outer_radius,
            start_angle: self.start_angle,
            end_angle: self.end_angle,
            color: self.color.into(),
            feather_px: self.feather_px,
        }
    }
}

/// A Slang shader for [`Ui::custom_element`]/[`Ui::stroke_custom`] (`SFT::UI::CustomShaderRef`).
///
/// Both entry points live in `shader_path`. `vertexMain` must build its geometry through
/// `Shaders/sturdy_common.slang`'s `uiQuadClipPosition()` (custom elements) or
/// `uiStrokeSegmentClipPosition()` (custom strokes), reading a `[[push_constant]]` struct whose
/// prefix the engine writes (32 bytes for elements, 48 for strokes); `push_constants` is appended
/// right after it, and the total must equal the shader's reflected push-constant size (Slang packs
/// HLSL-cbuffer-style, so a `float4` aligns to 16 bytes). Push constants only -- no texture or
/// buffer bindings.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct CustomShader {
    pub shader_path: String,
    pub module_name: String,
    /// `None` uses the engine default, `"fragmentMain"`.
    pub fragment_entry_point: Option<String>,
    pub push_constants: Vec<u8>,
}

impl CustomShader {
    fn to_ffi(&self) -> ffi::UiCustomShader {
        ffi::UiCustomShader {
            shader_path: self.shader_path.clone(),
            module_name: self.module_name.clone(),
            fragment_entry_point: self.fragment_entry_point.clone().unwrap_or_default(),
            push_constants: self.push_constants.clone(),
        }
    }
}

/// Scroll position/extent of a clipped [`ElementDesc`], as reported by [`Ui::scroll_metrics`].
/// Mirrors `SFT::UI::Context::ScrollMetrics`.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ScrollMetrics {
    pub offset: glam::Vec2,
    pub content_size: glam::Vec2,
    pub container_size: glam::Vec2,
    /// Whether the container actually scrolls (has overflow) along each axis.
    pub horizontal: bool,
    pub vertical: bool,
}

/// Closes the [`ElementDesc`] opened by [`Ui::element`] when dropped.
#[must_use]
pub struct ElementScope {
    open: bool,
}

impl Drop for ElementScope {
    fn drop(&mut self) {
        if self.open {
            ffi::ui_end_element();
        }
    }
}

/// How a UI image samples its texture. See [`Ui::image_sampled`].
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ImageSampling {
    #[default]
    Linear,
    Nearest,
}

/// Where a UI font comes from.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FontSource {
    /// A font file (TTF/OTF/TTC first face).
    File(std::path::PathBuf),
    /// Font file bytes already in memory (an embedded font).
    Bytes(Vec<u8>),
    /// Font file bytes that live for the whole program (an `include_bytes!` font). Unlike [`FontSource::Bytes`] they are
    /// never copied: the engine reads them in place, so registering a large font stack costs next to nothing.
    Static(&'static [u8]),
    /// An installed font by family name (see [`system_font_families`]).
    System { family: String, bold: bool, italic: bool },
}

impl FontSource {
    /// An installed family, regular weight.
    pub fn system(family: impl Into<String>) -> Self {
        Self::System { family: family.into(), bold: false, italic: false }
    }

    fn to_ffi(&self, variations: &[FontVariation]) -> ffi::FontSource {
        let variations: Vec<ffi::FontVariation> =
            variations.iter().map(|v| ffi::FontVariation { tag: v.tag.clone(), value: v.value }).collect();
        match self {
            Self::File(path) => {
                ffi::FontSource { kind: 0, path: path.to_string_lossy().into_owned(), variations, ..Default::default() }
            }
            Self::Bytes(bytes) => ffi::FontSource { kind: 1, bytes: bytes.clone(), variations, ..Default::default() },
            Self::Static(bytes) => ffi::FontSource {
                kind: 3,
                static_ptr: bytes.as_ptr() as usize as u64,
                static_len: bytes.len() as u64,
                variations,
                ..Default::default()
            },
            Self::System { family, bold, italic } => ffi::FontSource {
                kind: 2,
                family: family.clone(),
                bold: *bold,
                italic: *italic,
                variations,
                ..Default::default()
            },
        }
    }
}

/// A UI font: the primary face, an optional color emoji face, and fallbacks tried in order for codepoints the
/// primary lacks (CJK, symbols). Register it under a font id with [`Engine::register_ui_font_stack`]; registering a
/// different stack under an id that is on screen is a live font change (text re-shapes on the next frame).
#[derive(Debug, Clone, PartialEq)]
pub struct FontStack {
    pub primary: FontSource,
    pub emoji: Option<FontSource>,
    pub fallbacks: Vec<FontSource>,
    /// Variable-font axis values applied to the primary and fallback faces (not the emoji face), e.g.
    /// `FontVariation::weight(600.0)`. Ignored by static fonts.
    pub variations: Vec<FontVariation>,
    /// OpenType features for all text in this font, comma separated: `kern,liga,-calt,onum,ss01`. Empty = the
    /// font's defaults.
    pub features: String,
}

/// One variable-font axis value.
#[derive(Debug, Clone, PartialEq)]
pub struct FontVariation {
    /// Four-character axis tag (`wght`, `wdth`, `slnt`, `opsz`, `ital`, or a custom axis).
    pub tag: String,
    pub value: f32,
}

impl FontVariation {
    /// The `wght` axis (100 thin .. 400 regular .. 700 bold .. 900 black).
    pub fn weight(value: f32) -> Self {
        Self { tag: "wght".into(), value }
    }
    /// The `wdth` axis, percent of normal width.
    pub fn width(percent: f32) -> Self {
        Self { tag: "wdth".into(), value: percent }
    }
    /// The `slnt` axis, degrees (negative leans right).
    pub fn slant(degrees: f32) -> Self {
        Self { tag: "slnt".into(), value: degrees }
    }
    /// The `opsz` axis, in points.
    pub fn optical_size(points: f32) -> Self {
        Self { tag: "opsz".into(), value: points }
    }
}

/// An axis a variable font declares. See [`font_variation_axes`].
#[derive(Debug, Clone, PartialEq)]
pub struct FontAxis {
    pub tag: String,
    pub min: f32,
    pub default: f32,
    pub max: f32,
}

/// The variation axes of a font (empty for a static font), so a settings screen knows whether a weight slider applies
/// and its range.
pub fn font_variation_axes(source: &FontSource) -> Result<Vec<FontAxis>, String> {
    let mut error = String::new();
    let axes = ffi::ui_font_variation_axes(&source.to_ffi(&[]), &mut error);
    if !error.is_empty() {
        return Err(error);
    }
    Ok(axes.into_iter().map(|a| FontAxis { tag: a.tag, min: a.min_value, default: a.default_value, max: a.max_value }).collect())
}

impl FontStack {
    pub fn new(primary: FontSource) -> Self {
        Self { primary, emoji: None, fallbacks: Vec::new(), variations: Vec::new(), features: String::new() }
    }

    #[must_use]
    pub fn variation(mut self, variation: FontVariation) -> Self {
        self.variations.push(variation);
        self
    }

    #[must_use]
    pub fn emoji(mut self, emoji: FontSource) -> Self {
        self.emoji = Some(emoji);
        self
    }

    #[must_use]
    pub fn fallback(mut self, fallback: FontSource) -> Self {
        self.fallbacks.push(fallback);
        self
    }
}

/// What a piece of text is for. Each role has a chain of fonts the engine's font manager walks: the bundled Maple fonts first for [`Ui`]
/// and [`Monospace`], the platform's own fonts for the rest (Segoe UI, SF, Cantarell, Noto, ...), with the bundled font as the safety net.
///
/// [`Ui`]: FontRole::Ui
/// [`Monospace`]: FontRole::Monospace
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum FontRole {
    /// The engine's default interface font (bundled Maple Mono NF).
    #[default]
    Ui,
    /// Text drawn inside the 3D scene.
    World,
    /// The operating system's own interface font.
    SystemUi,
    SansSerif,
    Serif,
    Monospace,
    /// Colour emoji.
    Emoji,
    /// Arrows, dingbats, miscellaneous symbols.
    Symbols,
    Math,
    /// Chinese, Japanese and Korean ideographs (the bundled Maple CN, or the platform's regional font).
    Cjk,
}

impl FontRole {
    pub(crate) fn name(self) -> &'static str {
        match self {
            Self::Ui => "ui",
            Self::World => "world",
            Self::SystemUi => "system-ui",
            Self::SansSerif => "sans-serif",
            Self::Serif => "serif",
            Self::Monospace => "monospace",
            Self::Emoji => "emoji",
            Self::Symbols => "symbols",
            Self::Math => "math",
            Self::Cjk => "cjk",
        }
    }
}

/// A font the engine's font manager should assemble: a role, optionally preferred families (generic names such as `monospace` work), a
/// weight and a slant. The result carries the colour emoji font (the bundled Noto Color Emoji unless [`crate::fonts`] picks another) and
/// fallbacks for the scripts the primary lacks (CJK, symbols, Arabic, Thai, ...); [`FontRequest::without_emoji`],
/// [`FontRequest::without_fallbacks`] and [`FontRequest::cover`] change that.
#[derive(Debug, Clone, PartialEq)]
pub struct FontRequest {
    pub role: FontRole,
    /// Tried before the role's own chain; the first that is installed or bundled wins.
    pub families: Vec<String>,
    /// CSS weight: 400 regular, 700 bold.
    pub weight: u16,
    pub italic: bool,
    /// OpenType features for all text in the font, comma separated (`kern,liga,-calt`). Any four-character tag is accepted, including ones only
    /// one font defines; a tag the font lacks does nothing (see [`RegisteredFont::unsupported_features`]).
    pub features: String,
    /// CSS-style `font-variant-*` settings; they become features that `features` can still override.
    pub variants: FontVariants,
    /// `font-variation-settings`: variable-font axes by tag, registered (`wght`, `wdth`, `slnt`, `ital`, `opsz`) or custom (`GRAD`, ...).
    pub variations: Vec<(String, f32)>,
    /// BCP 47 language of the text (`ja`, `zh-Hant`, `tr`); picks regional CJK fonts and `locl` forms. Empty = unspecified.
    pub language: String,
    /// Leave the colour emoji font out of the stack.
    pub no_emoji: bool,
    /// Leave the coverage fallbacks (CJK, symbols, other scripts) out of the stack.
    pub no_fallbacks: bool,
    /// The glyph groups the fallbacks must cover (see [`crate::fonts::GlyphGroup`]); empty = the engine's default list.
    pub groups: Vec<crate::fonts::GlyphGroup>,
    /// Emoji families tried, in order, before the manager's emoji font (see [`crate::fonts`]); for this stack only.
    pub emoji_families: Vec<String>,
    /// Families attached as fallbacks in this order, right after the primary and emoji font and before the ones the engine picks by coverage.
    /// A family that is not installed or registered is skipped. They stay when [`FontRequest::without_fallbacks`] is set.
    pub fallback_families: Vec<String>,
}

/// `font-variant-caps`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum CapsVariant {
    #[default]
    Normal = 0,
    SmallCaps = 1,
    AllSmallCaps = 2,
    PetiteCaps = 3,
    AllPetiteCaps = 4,
    Unicase = 5,
    TitlingCaps = 6,
}

/// A CSS tri-state: leave the font's default, force on, or force off.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum Toggle3 {
    #[default]
    Default = 0,
    On = 1,
    Off = 2,
}

/// `font-variant-*` settings, the common subset of what CSS and HTML's `<font>` styling can ask for. Everything not here is a raw feature
/// (see [`FontRequest::feature`]).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct FontVariants {
    pub caps: CapsVariant,
    /// 0 default, 1 lining, 2 oldstyle.
    pub figure: u8,
    /// 0 default, 1 proportional, 2 tabular.
    pub spacing: u8,
    /// 0 default, 1 diagonal, 2 stacked.
    pub fraction: u8,
    pub ordinal: bool,
    pub slashed_zero: bool,
    pub common_ligatures: Toggle3,
    pub discretionary_ligatures: Toggle3,
    pub historical_ligatures: Toggle3,
    pub contextual_alternates: Toggle3,
    pub kerning: Toggle3,
    /// 0 normal, 1 subscript, 2 superscript.
    pub position: u8,
    /// 0 default, 1 jis78, 2 jis83, 3 jis90, 4 jis04, 5 simplified, 6 traditional.
    pub east_asian: u8,
    pub full_width: bool,
    pub proportional_width: bool,
    pub ruby: bool,
    pub historical_forms: bool,
    /// Stylistic sets 1..=20.
    pub stylistic_sets: Vec<u8>,
    /// Character variants: (number 1..=99, alternate).
    pub character_variants: Vec<(u8, u32)>,
    pub swash: u32,
    pub ornaments: u32,
    pub annotation: u32,
}

impl FontRequest {
    pub fn new(role: FontRole) -> Self {
        Self {
            role,
            families: Vec::new(),
            weight: 400,
            italic: false,
            features: String::new(),
            variants: FontVariants::default(),
            variations: Vec::new(),
            language: String::new(),
            no_emoji: false,
            no_fallbacks: false,
            groups: Vec::new(),
            emoji_families: Vec::new(),
            fallback_families: Vec::new(),
        }
    }

    /// Prefers this emoji family for this stack (call again for alternates, tried in order).
    #[must_use]
    pub fn emoji_family(mut self, family: impl Into<String>) -> Self {
        self.emoji_families.push(family.into());
        self
    }

    /// Adds a fallback family, after the ones already added and before the engine's automatic ones. Put the CJK family first, then extras.
    #[must_use]
    pub fn fallback_family(mut self, family: impl Into<String>) -> Self {
        self.fallback_families.push(family.into());
        self
    }

    /// Leaves the colour emoji font out of the stack.
    #[must_use]
    pub fn without_emoji(mut self) -> Self {
        self.no_emoji = true;
        self
    }

    /// Leaves the coverage fallbacks out: only the primary font (and the emoji font) draws.
    #[must_use]
    pub fn without_fallbacks(mut self) -> Self {
        self.no_fallbacks = true;
        self
    }

    /// Adds a glyph group the fallbacks must cover. Without any, the engine's default list applies.
    #[must_use]
    pub fn cover(mut self, group: crate::fonts::GlyphGroup) -> Self {
        self.groups.push(group);
        self
    }

    /// Sets a variable-font axis (`font-variation-settings`): `("wght", 450.0)`, `("GRAD", 25.0)`. Axes the font lacks are ignored.
    #[must_use]
    pub fn variation(mut self, tag: &str, value: f32) -> Self {
        self.variations.push((tag.to_owned(), value));
        self
    }

    /// The language of the text (`"ja"`, `"zh-Hant"`, `"tr"`).
    #[must_use]
    pub fn language(mut self, language: impl Into<String>) -> Self {
        self.language = language.into();
        self
    }

    /// Replaces the CSS-style variants.
    #[must_use]
    pub fn variants(mut self, variants: FontVariants) -> Self {
        self.variants = variants;
        self
    }

    pub(crate) fn to_ffi(&self) -> ffi::FontSpecDesc {
        let v = &self.variants;
        ffi::FontSpecDesc {
            families: self.families.clone(),
            role: self.role.name().to_owned(),
            weight: self.weight,
            italic: self.italic,
            features: self.features.clone(),
            language: self.language.clone(),
            variants: ffi::FontVariantsDesc {
                caps: v.caps as u8,
                figure: v.figure,
                spacing: v.spacing,
                fraction: v.fraction,
                ordinal: v.ordinal,
                slashed_zero: v.slashed_zero,
                common_ligatures: v.common_ligatures as u8,
                discretionary_ligatures: v.discretionary_ligatures as u8,
                historical_ligatures: v.historical_ligatures as u8,
                contextual_alternates: v.contextual_alternates as u8,
                kerning: v.kerning as u8,
                position: v.position,
                east_asian: v.east_asian,
                full_width: v.full_width,
                proportional_width: v.proportional_width,
                ruby: v.ruby,
                historical_forms: v.historical_forms,
                stylistic_sets: v.stylistic_sets.clone(),
                character_variants: v.character_variants.iter().map(|(number, _)| *number).collect(),
                character_variant_values: v.character_variants.iter().map(|(_, value)| *value).collect(),
                swash: v.swash,
                ornaments: v.ornaments,
                annotation: v.annotation,
            },
            variations: self.variations.iter().map(|(tag, value)| ffi::FontVariation { tag: tag.clone(), value: *value }).collect(),
            no_emoji: self.no_emoji,
            no_fallbacks: self.no_fallbacks,
            groups: self.groups.iter().map(|group| group.name().to_owned()).collect(),
            emoji_families: self.emoji_families.clone(),
            fallback_families: self.fallback_families.clone(),
        }
    }

    /// Prefers an installed family over the role's default.
    #[must_use]
    pub fn family(mut self, family: impl Into<String>) -> Self {
        self.families.push(family.into());
        self
    }

    #[must_use]
    pub fn weight(mut self, weight: u16) -> Self {
        self.weight = weight;
        self
    }

    #[must_use]
    pub fn italic(mut self, italic: bool) -> Self {
        self.italic = italic;
        self
    }

    /// Replaces the OpenType features with a comma-separated specification (`"liga, -calt, ss01, cv05=2"`).
    #[must_use]
    pub fn features(mut self, features: impl Into<String>) -> Self {
        self.features = features.into();
        self
    }

    /// Switches OpenType feature `tag` (four characters: `liga`, `smcp`, `ss01`, `zero`, `tnum`, ...) on.
    #[must_use]
    pub fn feature(self, tag: &str) -> Self {
        self.push_feature(tag.to_owned())
    }

    /// Switches OpenType feature `tag` off (`-calt` to stop contextual alternates, `-liga` to stop ligatures).
    #[must_use]
    pub fn feature_off(self, tag: &str) -> Self {
        self.push_feature(format!("-{tag}"))
    }

    /// Sets OpenType feature `tag` to `value`: the alternate to use for a character variant (`cv05` = 2), the stylistic alternate of `salt`.
    #[must_use]
    pub fn feature_value(self, tag: &str, value: u32) -> Self {
        self.push_feature(format!("{tag}={value}"))
    }

    /// Switches on every feature in `tags`.
    #[must_use]
    pub fn with_features<'a>(self, tags: impl IntoIterator<Item = &'a str>) -> Self {
        tags.into_iter().fold(self, |request, tag| request.feature(tag))
    }

    fn push_feature(mut self, specification: String) -> Self {
        if !self.features.trim().is_empty() {
            self.features.push(',');
        }
        self.features.push_str(&specification);
        self
    }
}

/// One OpenType feature a font defines: what a "font flags" list is made of.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FontFeature {
    /// Four-character tag: `liga`, `smcp`, `ss01`, `cv05`, `zero`, ...
    pub tag: String,
    /// The engine's description of the registered feature ("Standard Ligatures"); empty for an unregistered tag.
    pub name: String,
    /// The font's own label for it (a stylistic set's name); empty when it has none.
    pub label: String,
    /// Defined in the font's substitution table (`GSUB`).
    pub substitution: bool,
    /// Defined in the font's positioning table (`GPOS`).
    pub positioning: bool,
    /// For a character variant, how many alternates the font names; 0 otherwise.
    pub variants: u32,
}

/// The OpenType features the font `request` resolves to defines (ligatures, small caps, stylistic sets, numeral styles, ...), optionally
/// narrowed to a script tag (`"Latn"`, `"Arab"`, `"Hani"`) and a BCP 47 language (`"tr"`); empty strings mean all.
pub fn font_features(request: &FontRequest, script: &str, language: &str) -> Result<Vec<FontFeature>, String> {
    let mut error = String::new();
    let features = ffi::ui_font_features(&request.to_ffi(), script, language, &mut error);
    if !error.is_empty() {
        return Err(error);
    }
    Ok(features
        .into_iter()
        .map(|f| FontFeature {
            tag: f.tag,
            name: f.name,
            label: f.label,
            substitution: f.in_gsub,
            positioning: f.in_gpos,
            variants: f.variants,
        })
        .collect())
}

/// The script tags the font `request` resolves to has layout features for.
pub fn font_scripts(request: &FontRequest) -> Result<Vec<String>, String> {
    let mut error = String::new();
    let scripts = ffi::ui_font_scripts(&request.to_ffi(), &mut error);
    if error.is_empty() { Ok(scripts) } else { Err(error) }
}

/// One variation axis of a variable font, registered or custom.
#[derive(Debug, Clone, PartialEq)]
pub struct FontVariationAxis {
    /// Four-character tag: `wght`, `wdth`, `slnt`, `ital`, `opsz`, or a custom one such as `GRAD`.
    pub tag: String,
    /// The font's name for the axis ("Weight", "Grade"); empty when it has none.
    pub name: String,
    pub min: f32,
    pub default: f32,
    pub max: f32,
    /// A registered axis rather than a custom one.
    pub registered: bool,
}

/// The variation axes of the font `request` resolves to (empty for a static font), including custom ones, so a settings screen can offer
/// sliders for whatever the font defines.
pub fn font_axes(request: &FontRequest) -> Result<Vec<FontVariationAxis>, String> {
    let mut error = String::new();
    let axes = ffi::ui_font_axes(&request.to_ffi(), &mut error);
    if !error.is_empty() {
        return Err(error);
    }
    Ok(axes
        .into_iter()
        .map(|a| FontVariationAxis {
            tag: a.tag,
            name: a.name,
            min: a.min_value,
            default: a.default_value,
            max: a.max_value,
            registered: a.registered,
        })
        .collect())
}

/// A font ready to use on one run of text, from [`crate::Engine::ui_font`]: the HTML `<font>` element. Put it on a
/// [`RichSpan`](crate::widgets::RichSpan) with `RichSpan::font`, or use `id` as a text style's `font_id`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct UiFont {
    /// The UI font id; the same request always gets the same id.
    pub id: u16,
    pub synthetic_bold: bool,
    pub synthetic_italic: bool,
    /// Requested features that are switched on but the primary font defines nothing for.
    pub unsupported_features: Vec<String>,
}

/// What registering a [`FontRequest`] produced.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RegisteredFont {
    /// The face found is lighter than requested: set `RichSpan::bold` so the engine thickens the glyphs.
    pub synthetic_bold: bool,
    /// The face found is upright but italic was requested: set `RichSpan::italic` so the engine slants the glyphs.
    pub synthetic_italic: bool,
    /// One line per font in the stack (primary, emoji, fallbacks) and where it came from.
    pub description: String,
    /// Requested features that are switched on but that the primary font defines nothing for (they are harmless, and do nothing).
    pub unsupported_features: Vec<String>,
}

/// The four UI font ids of one family, from [`Engine::register_ui_font_family`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FontFamilyIds {
    pub regular: u16,
    pub bold: u16,
    pub italic: u16,
    pub bold_italic: u16,
    /// Some face of the family lacks a real bold: spans in `bold` / `bold_italic` should set `RichSpan::bold`.
    pub synthetic_bold: bool,
    /// Some face of the family lacks a real italic: spans in `italic` / `bold_italic` should set `RichSpan::italic`.
    pub synthetic_italic: bool,
}

impl crate::Engine<'_> {
    /// Registers, or replaces live, UI font `font_id` from the engine's font manager: the stack for `request` (see [`FontRequest`]).
    pub fn register_ui_font_role(&mut self, font_id: u16, request: &FontRequest) -> Result<RegisteredFont, String> {
        let result = ffi::ui_register_font_role(self.view_mut(), font_id, &request.to_ffi());
        if result.error.is_empty() {
            Ok(RegisteredFont {
                synthetic_bold: result.synthetic_bold,
                synthetic_italic: result.synthetic_italic,
                description: result.description,
                unsupported_features: result.unsupported_features,
            })
        } else {
            Err(result.error)
        }
    }

    /// The HTML `<font>` element: a font for one run of text. Describe it with a [`FontRequest`] -- family, weight, slant, language, OpenType
    /// features of any tag, `font-variant-*` settings, variable-font axes -- and get a UI font id back (the same id for the same request), with no
    /// ids to manage. Use it on a run with `RichSpan::font`; size, color and letter spacing are `RichSpan` fields.
    pub fn ui_font(&mut self, request: &FontRequest) -> Result<UiFont, String> {
        let result = ffi::ui_font_for(self.view_mut(), &request.to_ffi());
        if result.error.is_empty() {
            Ok(UiFont {
                id: result.font_id,
                synthetic_bold: result.synthetic_bold,
                synthetic_italic: result.synthetic_italic,
                unsupported_features: result.unsupported_features,
            })
        } else {
            Err(result.error)
        }
    }

    /// Registers the regular, bold, italic and bold-italic faces of `request`'s family under `base_id`, `base_id + 1`, `+ 2` and `+ 3`. Real
    /// bold and italic faces are used where the family has them; where it does not (the bundled Maple ships only a regular), the result says
    /// to synthesize them.
    pub fn register_ui_font_family(&mut self, base_id: u16, request: &FontRequest) -> Result<FontFamilyIds, String> {
        self.register_ui_font_family_weighted(base_id, request, &FontFamilyWeights::from_request(request))
    }

    /// Like [`Self::register_ui_font_family`], with a CSS weight for each of the four faces instead of deriving them from `request.weight`
    /// (a settings screen with one weight per slot). `request.weight` and `request.italic` are ignored.
    pub fn register_ui_font_family_weighted(&mut self, base_id: u16, request: &FontRequest, weights: &FontFamilyWeights) -> Result<FontFamilyIds, String> {
        let mut ids = FontFamilyIds {
            regular: base_id,
            bold: base_id + 1,
            italic: base_id + 2,
            bold_italic: base_id + 3,
            synthetic_bold: false,
            synthetic_italic: false,
        };
        for (id, weight, bold, italic) in [
            (ids.regular, weights.regular, false, false),
            (ids.bold, weights.bold, true, false),
            (ids.italic, weights.italic, false, true),
            (ids.bold_italic, weights.bold_italic, true, true),
        ] {
            let variant = FontRequest { weight, italic, ..request.clone() };
            let registered = self.register_ui_font_role(id, &variant)?;
            ids.synthetic_bold |= bold && registered.synthetic_bold;
            ids.synthetic_italic |= italic && registered.synthetic_italic;
        }
        Ok(ids)
    }
}

/// The CSS weight of each face [`Engine::register_ui_font_family_weighted`] registers.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FontFamilyWeights {
    pub regular: u16,
    pub bold: u16,
    pub italic: u16,
    pub bold_italic: u16,
}

impl FontFamilyWeights {
    /// What [`Engine::register_ui_font_family`] uses: the request's weight for regular and italic (a "light" body font stays light), at least
    /// 700 for the bold ones.
    pub fn from_request(request: &FontRequest) -> Self {
        Self { regular: request.weight, bold: request.weight.max(700), italic: request.weight, bold_italic: request.weight.max(700) }
    }
}

fn register_font_stack(view: Pin<&mut EngineView>, font_id: u16, stack: &FontStack) -> Result<(), String> {
    let none = ffi::FontSource { kind: 255, ..Default::default() };
    let emoji = stack.emoji.as_ref().map_or(none, |source| source.to_ffi(&[]));
    let fallbacks: Vec<ffi::FontSource> = stack.fallbacks.iter().map(|source| source.to_ffi(&stack.variations)).collect();
    let error =
        ffi::ui_register_font_stack(view, font_id, &stack.primary.to_ffi(&stack.variations), &emoji, &fallbacks, &stack.features);
    if error.is_empty() { Ok(()) } else { Err(error) }
}

/// Lets the UI draw all of a frame's textures through one descriptor table instead of one bind group each. On by default
/// on every graphics API; it only takes effect where the device can index descriptors, and the renderer rebuilds itself on
/// the next frame when this changes. `STURDY_UI_BINDLESS=0/1` in the environment overrides it.
pub fn set_bindless_textures(enabled: bool) {
    ffi::ui_set_bindless_textures(enabled);
}

/// Whether bindless UI textures are allowed (see [`set_bindless_textures`]); not whether the device is using them.
pub fn bindless_textures() -> bool {
    ffi::ui_bindless_textures()
}

/// Every installed font family name, sorted. The first call scans the system font directories (slow-ish; cache it).
pub fn system_font_families() -> Vec<String> {
    ffi::ui_system_font_families()
}

impl crate::Engine<'_> {
    /// Registers, or replaces live, UI font `font_id`. Font id 0 is the engine's embedded default until replaced.
    pub fn register_ui_font_stack(&mut self, font_id: u16, stack: &FontStack) -> Result<(), String> {
        register_font_stack(self.view_mut(), font_id, stack)
    }

    /// Gives the engine's embedded default UI font (id 0 until replaced) a colour emoji font and a fallback for what it lacks (CJK, symbols), so an
    /// application that ships those fonts need not build a font stack of its own. Both are read in place and must live for the whole program (an
    /// `include_bytes!` font); `None` leaves that part out. Text re-shapes on the next frame.
    pub fn set_default_ui_font_fallbacks(&mut self, emoji: Option<&'static [u8]>, fallback: Option<&'static [u8]>) -> Result<(), String> {
        let none = ffi::FontSource { kind: 255, ..Default::default() };
        let source = |bytes: Option<&'static [u8]>| bytes.map_or_else(|| none.clone(), |bytes| FontSource::Static(bytes).to_ffi(&[]));
        let error = ffi::ui_set_default_font_fallbacks(self.view_mut(), &source(emoji), &source(fallback));
        if error.is_empty() { Ok(()) } else { Err(error) }
    }

    /// Forgets UI font `font_id` (id 0 falls back to the embedded default font).
    pub fn unregister_ui_font(&mut self, font_id: u16) {
        ffi::ui_unregister_font(self.view_mut(), font_id);
    }
}

/// HDR displays: scales the reference white the UI is composed at (1.0 = the display's SDR white; raise it to make UI
/// brighter against HDR content). Takes effect on the next frame.
pub fn set_hdr_reference_white(scale: f32) {
    ffi::ui_set_hdr_reference_white(scale);
}

/// HDR displays: the absolute reference white, in nits, the UI is composed at. 0 (the default) uses the window
/// compositor's SDR white level when it reports one. [`set_hdr_reference_white`] still scales it. Takes effect on the
/// next frame.
pub fn set_hdr_paper_white_nits(nits: f32) {
    ffi::ui_set_hdr_paper_white_nits(nits);
}

/// `true` lays the UI out in framebuffer pixels (pixel-art or design-size UI); `false`, the default, lays it out in
/// logical units that follow the window's content scale (DPI), which is what an application UI wants.
pub fn set_raw_pixel_layout(raw: bool) {
    ffi::ui_set_raw_pixel_layout(raw);
}

/// What decides where elements react to the pointer ([`Ui::hovered`], [`Ui::clicked`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum HitTestMode {
    /// Like CSS: a transform moves the reactive area with the drawing, a clip-path cuts it, an element drawn above that draws something covers
    /// the ones below, and masks do not matter (a masked-out part still reacts). The default.
    #[default]
    Css,
    /// CSS's rules with masks made reactive: where a mask hides an element (alpha below 0.1) it does not react. An image mask needs the
    /// texture's pixels (a texture made from data has them); without them that part stays reactive.
    Fixed,
}

/// Chooses the hit-test mode of the on-screen UI. Takes effect at the next frame.
pub fn set_hit_test_mode(mode: HitTestMode) {
    ffi::ui_set_hit_test_fixed(mode == HitTestMode::Fixed);
}

/// Shows or hides the layout engine's inspector: a panel on the right listing the element tree with each element's id, size and
/// configuration, which highlights the element under the pointer. The UI lays out narrower by the panel's width while it is on.
/// Off by default; takes effect at the next frame.
pub fn set_debug_view(enabled: bool) {
    ffi::ui_set_debug_view(enabled);
}

/// Whether the layout inspector is on. It turns itself off when the user presses its close button, so an application that mirrors the
/// state in a setting reads this to follow along.
pub fn debug_view() -> bool {
    ffi::ui_debug_view()
}

/// The colors of the layout inspector ([`set_debug_view`]), straight-alpha sRGB. The defaults are the inspector's own dark theme; set these
/// from the application's palette so it matches.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct DebugViewTheme {
    /// The element list's background (alternating rows with `surface_alt`) and the panels.
    pub surface: glam::Vec4,
    pub surface_alt: glam::Vec4,
    /// Lines, borders and secondary text.
    pub muted: glam::Vec4,
    pub text: glam::Vec4,
    /// The row of the selected element.
    pub selected_row: glam::Vec4,
    /// Laid over the element the pointer is on in the list; give it some transparency.
    pub highlight: glam::Vec4,
    pub close: glam::Vec4,
    /// Notes about an element (offscreen, duplicate id).
    pub warning: glam::Vec4,
    /// The tags naming what an element has.
    pub tag_border: glam::Vec4,
    pub tag_floating: glam::Vec4,
    pub tag_scroll: glam::Vec4,
    pub tag_aspect: glam::Vec4,
    pub tag_image: glam::Vec4,
    pub tag_text: glam::Vec4,
    pub tag_custom: glam::Vec4,
    pub tag_shared: glam::Vec4,
}

impl Default for DebugViewTheme {
    fn default() -> Self {
        let c = glam::Vec4::new;
        Self {
            surface: c(0.2275, 0.2196, 0.2039, 1.0),
            surface_alt: c(0.2431, 0.2353, 0.2275, 1.0),
            muted: c(0.5529, 0.5216, 0.5294, 1.0),
            text: c(0.9333, 0.8863, 0.9059, 1.0),
            selected_row: c(0.4, 0.3137, 0.3059, 1.0),
            highlight: c(0.6588, 0.2588, 0.1098, 0.3922),
            close: c(0.851, 0.3569, 0.2627, 1.0),
            warning: c(0.9529, 0.5255, 0.1882, 1.0),
            tag_border: c(0.4235, 0.3569, 0.4824, 1.0),
            tag_floating: c(0.9804, 0.4118, 0.0, 1.0),
            tag_scroll: c(0.949, 0.7686, 0.3529, 1.0),
            tag_aspect: c(0.3961, 0.5843, 0.7608, 1.0),
            tag_image: c(0.4745, 0.7412, 0.6039, 1.0),
            tag_text: c(0.4118, 0.8235, 0.9059, 1.0),
            tag_custom: c(0.0431, 0.2824, 0.4196, 1.0),
            tag_shared: c(0.9529, 0.5255, 0.1882, 1.0),
        }
    }
}

impl DebugViewTheme {
    fn colors(&self) -> [glam::Vec4; 16] {
        [
            self.surface, self.surface_alt, self.muted, self.text, self.selected_row, self.highlight, self.close, self.warning,
            self.tag_border, self.tag_floating, self.tag_scroll, self.tag_aspect, self.tag_image, self.tag_text, self.tag_custom, self.tag_shared,
        ]
    }

    fn from_colors(colors: [glam::Vec4; 16]) -> Self {
        let [surface, surface_alt, muted, text, selected_row, highlight, close, warning, tag_border, tag_floating, tag_scroll, tag_aspect, tag_image, tag_text, tag_custom, tag_shared] =
            colors;
        Self {
            surface, surface_alt, muted, text, selected_row, highlight, close, warning, tag_border, tag_floating, tag_scroll, tag_aspect, tag_image,
            tag_text, tag_custom, tag_shared,
        }
    }
}

/// Sets the layout inspector's colors (see [`DebugViewTheme`]); they apply from the next layout. Call it from game logic, between layouts.
pub fn set_debug_view_theme(theme: &DebugViewTheme) {
    let mut colors = [0.0_f32; 64];
    for (i, color) in theme.colors().iter().enumerate() {
        colors[i * 4..i * 4 + 4].copy_from_slice(&color.to_array());
    }
    ffi::ui_set_debug_view_theme(&ffi::UiDebugViewTheme { colors });
}

/// The colors the inspector is using now.
pub fn debug_view_theme() -> DebugViewTheme {
    let native = ffi::ui_debug_view_theme();
    let mut colors = [glam::Vec4::ZERO; 16];
    for (i, color) in colors.iter_mut().enumerate() {
        *color = glam::Vec4::from_slice(&native.colors[i * 4..i * 4 + 4]);
    }
    DebugViewTheme::from_colors(colors)
}

/// Installs (or replaces) the process-wide per-frame UI draw closure. Called once per frame once
/// the engine-loop wiring described in this module's doc comment exists; `draw` builds the whole
/// UI tree for that frame through the [`Ui`] it's given.
pub fn install_draw_hook<F>(mut draw: F)
where
    F: FnMut(&mut Ui<'_>) + Send + 'static,
{
    let handle = UiDrawHandle {
        draw: Box::new(move |view: Pin<&mut EngineView>| {
            let mut ui = Ui::new(view);
            draw(&mut ui);
        }),
    };
    ffi::ui_set_draw_hook(Box::new(handle));
}

/// Removes whatever draw hook is currently installed.
pub fn clear_draw_hook() {
    ffi::ui_clear_draw_hook();
}

// ---------------------------------------------------------------------------------------------
// Docking
// ---------------------------------------------------------------------------------------------

/// Which part of a target leaf a docked panel lands in: `Center` adds it as another tab,
/// the edges split the leaf. Mirrors `SFT::UI::Docking::DockDropZone`.
pub use ffi::UiDockZone as DockZone;

/// Where to insert a panel in [`DockWorkspace::add_panel`]. Mirrors
/// `SFT::UI::Docking::DockPlacement`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DockPlacement {
    /// A leaf node id, e.g. from [`DockWorkspace::focused_leaf`].
    pub target_node: u32,
    pub zone: DockZone,
}

/// What the user did to a [`DockWorkspace`] this frame. The workspace doesn't act on these
/// itself -- remove a closed panel with [`DockWorkspace::remove_panel`], or open a torn-off panel
/// in its own window, as your app sees fit.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct DockEvents {
    /// Panels dragged out of the workspace, with their workspace-local drop position.
    pub tear_offs: Vec<(String, glam::Vec2)>,
    /// Panels whose close button was clicked.
    pub close_requests: Vec<String>,
}

/// An editor-style docking layout (`SFT::UI::Docking::DockWorkspace`): panels as tabs in leaves
/// that can be split, resized by dragging dividers, reordered and re-docked by dragging tabs, and
/// torn off. Create it once and keep it (e.g. captured in the draw hook closure); each frame,
/// inside the draw hook:
///
/// ```ignore
/// workspace.begin_frame(ui, glam::vec4(0.0, 0.0, 1280.0, 720.0), dt);
/// for id in ["scene", "inspector"] {
///     if let Some(_content) = workspace.panel_content(ui, id) {
///         // build this panel's UI as children
///     }
/// }
/// let events = workspace.end_frame(ui);
/// ```
pub struct DockWorkspace {
    inner: UniquePtr<ffi::DockWorkspace>,
}

impl DockWorkspace {
    /// `id_prefix` namespaces the element ids the workspace's chrome generates; make it unique
    /// per workspace.
    pub fn new(id_prefix: &str) -> Self {
        Self { inner: ffi::ui_dock_workspace_new(id_prefix) }
    }

    /// Adds a panel (tab). `None` placement lets the workspace choose (the focused leaf, else the
    /// root). Returns `false` if `id` already exists or `placement` is invalid.
    pub fn add_panel(&mut self, id: &str, title: &str, closable: bool, placement: Option<DockPlacement>) -> bool {
        let placement = match placement {
            Some(p) => ffi::UiDockPlacement { has_placement: true, target_node: p.target_node, zone: p.zone },
            None => ffi::UiDockPlacement::default(),
        };
        ffi::ui_dock_add_panel(self.inner.pin_mut(), id, title, closable, &placement)
    }

    pub fn remove_panel(&mut self, id: &str) {
        ffi::ui_dock_remove_panel(self.inner.pin_mut(), id);
    }

    pub fn has_panel(&self, id: &str) -> bool {
        ffi::ui_dock_has_panel(&self.inner, id)
    }

    /// Moves panel `id` into `target` — the cross-window docking primitive (each window keeps its
    /// own workspace). `None` placement lets `target` choose. Returns `false`, changing nothing,
    /// if this workspace lacks the panel or `target` rejects it (duplicate id, bad placement).
    pub fn transfer_panel(&mut self, target: &mut DockWorkspace, id: &str, placement: Option<DockPlacement>) -> bool {
        let placement = match placement {
            Some(p) => ffi::UiDockPlacement { has_placement: true, target_node: p.target_node, zone: p.zone },
            None => ffi::UiDockPlacement::default(),
        };
        ffi::ui_dock_transfer_panel(self.inner.pin_mut(), target.inner.pin_mut(), id, &placement)
    }

    /// Title and closable flag of panel `id`, if present.
    pub fn panel_info(&self, id: &str) -> Option<(String, bool)> {
        let mut out = ffi::UiDockPanelInfo::default();
        ffi::ui_dock_panel_info(&self.inner, id, &mut out).then(|| (out.title, out.closable))
    }

    /// The tab drag in progress in this workspace, if any: `(panel id, source leaf, workspace-local
    /// pointer)`. Use it to drive [`DockWorkspace::preview_foreign_drag`] on another window's workspace.
    pub fn active_tab_drag(&self) -> Option<(String, u32, glam::Vec2)> {
        let mut out = ffi::UiDockTabDrag::default();
        ffi::ui_dock_active_tab_drag(&self.inner, &mut out)
            .then(|| (out.panel, out.source_leaf, glam::Vec2::from(out.pointer)))
    }

    /// While a tab from *another* workspace is dragged over this one: previews (drawing the drop
    /// guide) and, when `released`, drops `foreign_panel` at the pointer (workspace-local). Returns
    /// whether the drop was applied — then remove the panel from the source with
    /// [`DockWorkspace::remove_panel`]. Only inside a UI frame.
    pub fn preview_foreign_drag(&mut self, foreign_panel: &str, local_pointer: glam::Vec2, released: bool) -> bool {
        ffi::ui_dock_preview_foreign_drag(self.inner.pin_mut(), foreign_panel, local_pointer.into(), released)
    }

    /// The placement a foreign drag at `local_pointer` currently targets, drawing its drop guide.
    pub fn foreign_drag_target(&mut self, local_pointer: glam::Vec2) -> Option<DockPlacement> {
        let mut out = ffi::UiDockPlacement::default();
        ffi::ui_dock_preview_foreign_drag_target(self.inner.pin_mut(), local_pointer.into(), &mut out)
            .then_some(DockPlacement { target_node: out.target_node, zone: out.zone })
    }

    pub fn clear_foreign_drag_preview(&mut self) {
        ffi::ui_dock_clear_foreign_drag_preview(self.inner.pin_mut());
    }

    pub fn is_empty(&self) -> bool {
        ffi::ui_dock_is_empty(&self.inner)
    }

    /// The leaf the user last interacted with, as a [`DockPlacement::target_node`].
    pub fn focused_leaf(&self) -> Option<u32> {
        u32::try_from(ffi::ui_dock_focused_leaf(&self.inner)).ok()
    }

    pub fn set_content_background(&mut self, color: impl Into<glam::Vec4>) {
        ffi::ui_dock_set_content_background(self.inner.pin_mut(), color.into().into());
    }

    /// Lays out the workspace in `rect` (`x, y, width, height`) and draws its chrome for this
    /// frame. Call before any [`DockWorkspace::panel_content`].
    pub fn begin_frame(&mut self, _ui: &mut Ui<'_>, rect: glam::Vec4, delta_seconds: f32) -> bool {
        ffi::ui_dock_begin_frame(self.inner.pin_mut(), rect.into(), delta_seconds)
    }

    /// Opens an element covering panel `id`'s content area, if it's the visible tab of its leaf
    /// this frame. Build the panel's UI as children while the returned scope is alive.
    #[must_use]
    pub fn panel_content(&self, _ui: &mut Ui<'_>, id: &str) -> Option<ElementScope> {
        ffi::ui_dock_begin_panel_content(&self.inner, id).then_some(ElementScope { open: true })
    }

    /// Finishes the frame and returns what the user did to the workspace.
    pub fn end_frame(&mut self, _ui: &mut Ui<'_>) -> DockEvents {
        let events = ffi::ui_dock_end_frame(self.inner.pin_mut());
        DockEvents {
            tear_offs: events
                .tear_off_panels
                .into_iter()
                .zip(events.tear_off_positions.chunks_exact(2).map(|p| glam::vec2(p[0], p[1])))
                .collect(),
            close_requests: events.close_requests,
        }
    }
}

/// Shortens `content` with a trailing ellipsis until `width_of(candidate) <= max_width`, keeping as much text as
/// fits. Binary search over character boundaries, so a long string costs O(log n) measurements. Pure apart from
/// `width_of`, so it is unit tested without an engine.
pub fn ellipsize_with(content: &str, max_width: f32, width_of: impl Fn(&str) -> f32) -> String {
    if width_of(content) <= max_width {
        return content.to_owned();
    }
    const ELLIPSIS: char = '\u{2026}';
    let boundaries: Vec<usize> = content.char_indices().map(|(i, _)| i).collect();
    let build = |keep: usize| -> String {
        let cut = boundaries.get(keep).copied().unwrap_or(content.len());
        let mut out = content[..cut].trim_end().to_owned();
        out.push(ELLIPSIS);
        out
    };
    // Largest `keep` (characters kept before the ellipsis) that fits; `keep == 0` is just the ellipsis.
    let (mut low, mut high) = (0usize, boundaries.len());
    while low < high {
        let mid = (low + high).div_ceil(2);
        if width_of(&build(mid)) <= max_width {
            low = mid;
        } else {
            high = mid - 1;
        }
    }
    build(low)
}

#[cfg(test)]
mod ellipsize_tests {
    use super::ellipsize_with;

    // A monospace stand-in: every char is 10 px wide.
    fn width(text: &str) -> f32 {
        text.chars().count() as f32 * 10.0
    }

    #[test]
    fn fitting_text_is_unchanged() {
        assert_eq!(ellipsize_with("hello", 50.0, width), "hello");
    }

    #[test]
    fn long_text_is_cut_to_the_width_with_an_ellipsis() {
        let cut = ellipsize_with("hello world", 60.0, width);
        assert_eq!(cut, "hello\u{2026}");
        assert!(width(&cut) <= 60.0);
    }

    #[test]
    fn degenerate_widths_still_produce_something_sane() {
        assert_eq!(ellipsize_with("hello", 10.0, width), "\u{2026}");
        assert_eq!(ellipsize_with("hello", 0.0, width), "\u{2026}");
        assert_eq!(ellipsize_with("", 0.0, width), "");
    }

    #[test]
    fn cuts_on_character_boundaries() {
        let cut = ellipsize_with("ééééééé", 40.0, width);
        assert_eq!(cut, "ééé\u{2026}");
    }

    #[test]
    fn trailing_space_before_the_ellipsis_is_dropped() {
        assert_eq!(ellipsize_with("ab cd ef", 40.0, width), "ab\u{2026}");
    }
}
