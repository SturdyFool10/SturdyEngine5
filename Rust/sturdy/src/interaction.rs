//! The interaction an application used to hand-roll: double clicks, drag and drop, tweens, anchored popovers and a named stacking
//! order. Everything here is a thin layer over `SFT::UI::Context`; the state lives in the engine's UI context (flat, per-element-id
//! tables), so an app keeps no previous-frame copies, timers or hit-test code of its own.
//!
//! ```ignore
//! // Reorderable list: every row is a source and a target.
//! for (i, row) in rows.iter().enumerate() {
//!     ui.element(&ElementDesc::new().id(format!("row-{i}")), || { /* ...draw the row... */ });
//!     ui.drag_source(&format!("row-{i}"), i as u64);
//!     let drop = ui.drop_target(&format!("row-{i}"));
//!     if drop.dropped { move_row(drop.payload as usize, i); }
//! }
//! if let Some(drag) = ui.drag() { /* draw the ghost at drag.position, with capture_pointer off */ }
//! ```

use glam::{Vec2, Vec4};
use sturdy_sys::ui_widgets::ffi;

use crate::ui::{Floating, FloatTarget, Ui};
use crate::widgets::Easing;

/// Named stacking order for `ElementDesc::z` and [`Floating::z_index`]. Spaced a thousand apart so a layer has room for its own
/// sub-order ([`UiLayer::z`]); every value fits a floating element's 16-bit z. Mirrors `SFT::UI::UiLayer`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
#[repr(i16)]
pub enum UiLayer {
    /// Ordinary content.
    Base = 0,
    /// Things pinned over scrolling content.
    Sticky = 1000,
    /// Drop-down lists and menus opened from a control.
    Dropdown = 2000,
    /// Popovers, cards and anything else anchored to an element.
    Popover = 3000,
    /// Tooltips, above the popover that spawned them.
    Tooltip = 4000,
    /// Modal dialogs and the scrim behind them.
    Modal = 5000,
    /// Toasts and notifications.
    Toast = 6000,
    /// The item being dragged.
    Drag = 7000,
    /// The layout engine's own debug view.
    Debug = 8000,
}

impl UiLayer {
    /// The z of this layer; `sub_order` (0..=999) orders things within it.
    pub const fn z(self, sub_order: u16) -> i16 {
        let offset = if sub_order > 999 { 999 } else { sub_order };
        self as i16 + offset as i16
    }
}

/// Which side of its anchor a popover opens on. Mirrors `SFT::UI::PopoverSide`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum PopoverSide {
    #[default]
    Bottom = 0,
    Top,
    Right,
    Left,
}

/// How a popover lines up along its anchor's edge. Mirrors `SFT::UI::PopoverAlign`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum PopoverAlign {
    /// Leading edges together (left for top/bottom, top for left/right).
    #[default]
    Start = 0,
    Center,
    End,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PopoverOptions {
    pub side: PopoverSide,
    pub align: PopoverAlign,
    /// Open on the opposite side when the preferred one does not fit and the other does better.
    pub flip: bool,
    /// Slide along the anchor's edge to stay on screen.
    pub shift: bool,
    /// Space between the anchor and the popover.
    pub gap: f32,
    /// Distance kept from every edge of the layout.
    pub margin: f32,
}

impl Default for PopoverOptions {
    fn default() -> Self {
        Self { side: PopoverSide::Bottom, align: PopoverAlign::Start, flip: true, shift: true, gap: 4.0, margin: 8.0 }
    }
}

/// Where [`Ui::place_popover`] put a popover.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PopoverPlacement {
    /// The popover's top-left corner, in layout units.
    pub position: Vec2,
    /// The side it ended up on (not the requested one when it flipped).
    pub side: PopoverSide,
    pub flipped: bool,
    /// `false` while the anchor has not been laid out yet and the popover hangs off the pointer instead.
    pub anchored: bool,
}

impl PopoverPlacement {
    /// A [`Floating`] that puts an element's top-left corner here: attached to the root, so no ancestor clips or scrolls it.
    pub fn floating(&self, z_index: i16) -> Floating {
        let mut floating = Floating::new(FloatTarget::Root);
        floating.element_attach_point = crate::ui::AttachPoint::LeftTop;
        floating.parent_attach_point = crate::ui::AttachPoint::LeftTop;
        floating.offset = self.position;
        floating.z_index = z_index;
        floating.clip_to_target = false;
        floating
    }
}

/// The drag in progress, or the one that ended this frame. See [`Ui::drag`].
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Drag {
    /// The button was released this frame: this frame, and only this one, is when a drop target acts.
    pub dropped: bool,
    /// What the source handed to [`Ui::drag_source`].
    pub payload: u64,
    pub start: Vec2,
    pub position: Vec2,
    pub delta: Vec2,
}

/// What a drag means for one element. See [`Ui::drop_target`].
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Drop {
    /// A drag is in progress and the pointer is over this target.
    pub over: bool,
    /// The drag was released over this target this frame.
    pub dropped: bool,
    pub payload: u64,
    /// The pointer in the target's own space, and as a 0..1 fraction of its size (`fraction.y < 0.5` is "before", in a list).
    pub local: Vec2,
    pub fraction: Vec2,
}

impl Ui<'_> {
    /// The press that began this frame landed on `id` and is the second (or later) press of a run: a double click. The engine counts
    /// presses that land close together in time and space; an app needs no timer.
    pub fn double_clicked(&self, id: &str) -> bool {
        ffi::ui_double_clicked(id)
    }

    /// Declares `id` (an element drawn this frame) as something that can be dragged, carrying `payload`. Call it every frame the
    /// source is visible, after drawing it. A press on it becomes a drag once the pointer moves [`Ui::set_drag_threshold`] away.
    pub fn drag_source(&self, id: &str, payload: u64) {
        ffi::ui_drag_source(id, payload);
    }

    /// `id` is the source of the drag in progress.
    pub fn dragging(&self, id: &str) -> bool {
        ffi::ui_dragging(id)
    }

    /// The drag in progress, if any. Draw the ghost at `position` (give it `capture_pointer: false`, so it does not take the pointer
    /// from the target under it).
    pub fn drag(&self) -> Option<Drag> {
        let d = ffi::ui_drag();
        d.active.then(|| Drag {
            dropped: d.dropped,
            payload: d.payload,
            start: d.start.into(),
            position: d.position.into(),
            delta: d.delta.into(),
        })
    }

    /// What the drag in progress means for the element `id`. Call it after drawing the target.
    pub fn drop_target(&self, id: &str) -> Drop {
        let d = ffi::ui_drop_target(id);
        Drop { over: d.over, dropped: d.dropped, payload: d.payload, local: d.local.into(), fraction: d.fraction.into() }
    }

    /// How far the pointer travels with the button held before a press on a drag source becomes a drag (default 4).
    pub fn set_drag_threshold(&self, distance: f32) {
        ffi::ui_set_drag_threshold(distance);
    }

    /// A value that eases toward `target` over `duration` seconds instead of jumping to it. State is kept per `id` by the engine
    /// and advances with the frame's delta, so the app keeps no animation timers. The first call returns `target` itself;
    /// changing `target` restarts from the current value; a tween not asked for during a frame is dropped.
    pub fn tween(&self, id: &str, target: f32, duration: f32, easing: Easing) -> f32 {
        ffi::ui_tween(id, target, duration, easing as u8)
    }

    /// Four lanes at once (colors, rectangles) on one clock.
    pub fn tween_vec4(&self, id: &str, target: Vec4, duration: f32, easing: Easing) -> Vec4 {
        ffi::ui_tween_vec4(id, target.to_array(), duration, easing as u8).into()
    }

    /// Whether tween `id` has not reached its target yet.
    pub fn tween_active(&self, id: &str) -> bool {
        ffi::ui_tween_active(id)
    }

    /// Whether any tween is still moving: keep requesting frames while this holds, stop when it does not.
    pub fn any_tween_active(&self) -> bool {
        ffi::ui_any_tween_active()
    }

    /// Where a popover of `size` goes against the element `anchor_id` (against the pointer while the anchor is not laid out), flipped
    /// to the other side and shifted so it stays inside the layout. Build the popover's element with
    /// [`PopoverPlacement::floating`].
    pub fn place_popover(&self, anchor_id: &str, size: Vec2, options: PopoverOptions) -> PopoverPlacement {
        let desc = ffi::PopoverOptionsDesc {
            side: options.side as u8,
            align: options.align as u8,
            flip: options.flip,
            shift: options.shift,
            gap: options.gap,
            margin: options.margin,
        };
        let placed = ffi::ui_place_popover(anchor_id, size.to_array(), &desc);
        PopoverPlacement {
            position: placed.position.into(),
            side: match placed.side {
                1 => PopoverSide::Top,
                2 => PopoverSide::Right,
                3 => PopoverSide::Left,
                _ => PopoverSide::Bottom,
            },
            flipped: placed.flipped,
            anchored: placed.anchored,
        }
    }
}

/// How to draw a collapsible body this frame. See [`Ui::collapse`].
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct CollapseFrame {
    /// 0 closed .. 1 open, eased.
    pub progress: f32,
    /// Draw the body at all: `false` once fully closed (no room taken, nothing to build).
    pub visible: bool,
    /// The body's height: [`crate::ui::Sizing::Fit`] when fully open (so it can still resize), a fixed fraction of the content's
    /// height while animating.
    pub height: Option<f32>,
    /// The body must clip its children vertically while it animates (`height` is then `Some`).
    pub clip: bool,
}

/// The id the body's content element must carry (one inner element, child of the body): [`Ui::collapse`] reads its height.
pub fn collapse_content_id(id: &str) -> String {
    format!("{id}/content")
}

impl Ui<'_> {
    /// A height transition for a collapsible section without storing a height: the open fraction is a tween on `id`, the natural height
    /// is the previous frame's height of the element with id [`collapse_content_id`]. `height: None` means "Fit" (fully open).
    pub fn collapse(&self, id: &str, open: bool, duration: f32, easing: Easing, fallback_height: f32) -> CollapseFrame {
        let progress = self.tween(&format!("{id}/collapse"), if open { 1.0 } else { 0.0 }, duration, easing).clamp(0.0, 1.0);
        if open && progress >= 1.0 {
            return CollapseFrame { progress, visible: true, height: None, clip: false };
        }
        if !open && progress <= 0.0 {
            return CollapseFrame { progress, visible: false, height: Some(0.0), clip: false };
        }
        let natural = self.element_bounds(&collapse_content_id(id)).map_or(fallback_height, |(_, size)| size.y);
        CollapseFrame { progress, visible: true, height: Some(natural * progress), clip: true }
    }
}

/// Everything needed to draw a tooltip this frame. See [`Ui::plan_tooltip`].
#[derive(Debug, Clone, PartialEq)]
pub struct TooltipPlan {
    /// The tooltip's outer size (text plus padding): give its element exactly this.
    pub size: Vec2,
    pub placement: PopoverPlacement,
}

/// Options for [`Ui::plan_tooltip`].
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TooltipOptions {
    /// The widest the tooltip (padding included) may be; longer text wraps.
    pub max_width: f32,
    /// Space between the text and the tooltip's edge.
    pub padding: f32,
    /// Where it goes against its anchor: above, centered, flipping below when there is no room.
    pub placement: PopoverOptions,
}

impl Default for TooltipOptions {
    fn default() -> Self {
        Self {
            max_width: 320.0,
            padding: 8.0,
            placement: PopoverOptions { side: PopoverSide::Top, align: PopoverAlign::Center, gap: 6.0, ..PopoverOptions::default() },
        }
    }
}

impl Ui<'_> {
    /// Plans a tooltip for `text` against the element `anchor_id` from what is known now: the text is measured wrapped this frame and
    /// the placement flips and shifts to stay on screen, so the tooltip has its right size and side on the frame it appears. Build its
    /// element `size` wide and tall, with `placement.floating(UiLayer::Tooltip.z(0))` (and `capture_pointer = false`).
    pub fn plan_tooltip(&self, anchor_id: &str, text: &str, style: &crate::ui::TextStyle, options: TooltipOptions) -> TooltipPlan {
        let mut style = *style;
        if style.wrap == crate::ui::TextWrap::None {
            style.wrap = crate::ui::TextWrap::Words;
        }
        let inner = (options.max_width - 2.0 * options.padding).max(1.0);
        let measured = self.measure_text_wrapped(&style, text, inner);
        let size = Vec2::new(measured.x.min(inner), measured.y) + Vec2::splat(2.0 * options.padding);
        TooltipPlan { size, placement: self.place_popover(anchor_id, size, options.placement) }
    }
}
