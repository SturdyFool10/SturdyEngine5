//! Raw `cxx` bindings for the engine's stateful UI widgets (`Renderer/UI/{Button,Toggle,Slider,
//! TextInput,ScrollArea,Dropdown}.hpp`), layered on the element/text primitives in [`crate::ui`].
//!
//! Every widget call acts on the UI frame currently open inside the draw hook (same rules as
//! `crate::ui`'s element functions) and identifies itself by the id in its [`UiElementDesc`]. The
//! per-widget state the engine keeps between frames (hover/press animation, slider drag, text
//! caret and selection, scrollbar fade, dropdown open/closed) lives in opaque C++ objects owned by
//! Rust through `UniquePtr`; keep one per widget instance across frames.
//!
//! Styles cross as plain color/number structs holding the engine's own defaults; fields the engine
//! has but this layer omits (composition slots, custom easing functions, highlighters) keep their
//! defaults.

#[cxx::bridge(namespace = "sturdy_rs::ui_widgets")]
pub mod ffi {
    /// `SFT::UI::ButtonStyle`.
    #[derive(Debug, Clone, Copy)]
    struct ButtonStyleDesc {
        idle: [f32; 4],
        hovered: [f32; 4],
        pressed: [f32; 4],
        disabled: [f32; 4],
        corner_radius: f32,
        transition_seconds: f32,
    }

    /// `SFT::UI::ToggleStyle`.
    #[derive(Debug, Clone, Copy)]
    struct ToggleStyleDesc {
        idle: [f32; 4],
        hovered: [f32; 4],
        checked: [f32; 4],
        disabled: [f32; 4],
        mark_color: [f32; 4],
        transition_seconds: f32,
    }

    /// Result of a button / checkbox / radio / switch. `ok == false` when there is no open UI
    /// frame or the engine threw.
    #[derive(Debug, Clone, Copy, Default)]
    struct ToggleOutcome {
        ok: bool,
        hovered: bool,
        pressed: bool,
        clicked: bool,
    }

    /// `SFT::UI::SliderKey`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum SliderKeyKind {
        Decrement,
        Increment,
        PageDecrement,
        PageIncrement,
        Minimum,
        Maximum,
    }

    /// `SFT::UI::SliderConfig` (+ `SliderInput`). The `has_*` flags stand for the engine's
    /// `optional<f64>`s.
    #[derive(Debug, Clone)]
    struct SliderConfigDesc {
        min: f64,
        max: f64,
        has_step: bool,
        step: f64,
        has_keyboard_step: bool,
        keyboard_step: f64,
        has_page_step: bool,
        page_step: f64,
        vertical: bool,
        reversed: bool,
        show_step_ticks: bool,
        ticks: Vec<f64>,
        /// Keyboard input to apply this frame, in order.
        keys: Vec<SliderKeyKind>,
        request_focus: bool,
        request_blur: bool,
    }

    /// `SFT::UI::SliderStyle`.
    #[derive(Debug, Clone, Copy)]
    struct SliderStyleDesc {
        track: [f32; 4],
        fill: [f32; 4],
        thumb: [f32; 4],
        thumb_hovered: [f32; 4],
        thumb_dragging: [f32; 4],
        tick: [f32; 4],
        track_thickness: f32,
        thumb_size: f32,
    }

    /// `SFT::UI::SliderResult`.
    #[derive(Debug, Clone, Copy, Default)]
    struct SliderOutcome {
        ok: bool,
        value: f64,
        changed: bool,
        committed: bool,
        adjusted: bool,
        cancelled: bool,
        hovered: bool,
        dragging: bool,
        focused: bool,
    }

    /// `SFT::UI::TextEditStyle` (the commonly tuned part).
    #[derive(Debug, Clone)]
    struct TextEditStyleDesc {
        idle: [f32; 4],
        hovered: [f32; 4],
        focused: [f32; 4],
        disabled: [f32; 4],
        border_idle: [f32; 4],
        border_focused: [f32; 4],
        text_color: [f32; 4],
        placeholder_color: [f32; 4],
        selection_color: [f32; 4],
        caret_color: [f32; 4],
        corner_radius: f32,
        font_id: u16,
        font_size: u16,
        caret_blink_seconds: f32,
        mask_characters: bool,
        wrap_lines: bool,
        /// Selectable, copyable, not editable (typing, deletion, cut and paste off).
        read_only: bool,
        /// Extra pixels between characters.
        letter_spacing: u16,
        /// Height of a line of text in pixels; 0 uses the font's own.
        line_height: u16,
        /// What may be typed or pasted: 0 anything, 1 integer, 2 unsigned integer, 3 decimal, 4 unsigned decimal, 5 hex.
        input_filter: u8,
        /// A text area as tall as its wrapped text needs, at least this many rows (0 = no minimum) ...
        min_lines: u16,
        /// ... and at most this many, scrolling inside beyond that (0 = no maximum). Both 0 leaves the height to the element.
        max_lines: u16,
        /// The width to wrap to before the widget has been laid out once; 0 = unknown.
        wrap_width_hint: f32,
    }

    /// `SFT::UI::Context::DragInfo`: the drag in progress (or the one that ended this frame).
    #[derive(Debug, Clone, Copy, Default)]
    struct DragSnapshot {
        active: bool,
        /// The button was released this frame: the frame a drop target acts on.
        dropped: bool,
        payload: u64,
        start: [f32; 2],
        position: [f32; 2],
        delta: [f32; 2],
    }

    /// `SFT::UI::Context::DropInfo`: what the drag in progress means for one target.
    #[derive(Debug, Clone, Copy, Default)]
    struct DropSnapshot {
        over: bool,
        dropped: bool,
        payload: u64,
        local: [f32; 2],
        fraction: [f32; 2],
    }

    /// `SFT::UI::PopoverOptions`.
    #[derive(Debug, Clone, Copy)]
    struct PopoverOptionsDesc {
        /// 0 bottom, 1 top, 2 right, 3 left.
        side: u8,
        /// 0 start, 1 center, 2 end.
        align: u8,
        flip: bool,
        shift: bool,
        gap: f32,
        margin: f32,
    }

    /// `SFT::UI::PopoverPlacement`.
    #[derive(Debug, Clone, Copy, Default)]
    struct PopoverPlacementDesc {
        position: [f32; 2],
        side: u8,
        flipped: bool,
        anchored: bool,
    }

    /// `SFT::UI::TextInputResult` / `TextAreaResult`.
    #[derive(Debug, Clone, Copy, Default)]
    struct TextEditOutcome {
        ok: bool,
        changed: bool,
        submitted: bool,
        focused: bool,
        /// A wrapped paragraph could not be wrapped to its final width yet; draw one more frame.
        relayout: bool,
    }

    /// One styled run of a rich text block (`SFT::UI::RichTextSpan`). `start`/`length` count Unicode scalars.
    #[derive(Debug, Clone, Copy, Default)]
    struct RichSpanDesc {
        start: usize,
        length: usize,
        has_color: bool,
        color: [f32; 4],
        has_font: bool,
        font_id: u16,
        size_scale: f32,
        underline: bool,
        strikethrough: bool,
        /// Raises (positive) or lowers (negative) the run from the baseline, as a fraction of the block's font size.
        baseline_shift: f32,
        /// 0 solid, 1 dashed, 2 dotted, 3 double.
        line_style: u8,
        /// Thickness in pixels of the underline and strikethrough; 0 picks one from the font size.
        line_thickness: f32,
        has_line_color: bool,
        line_color: [f32; 4],
        /// Takes no room and draws nothing; the characters stay in the text.
        hidden: bool,
        /// Thickened / slanted glyphs for a face with no bold / italic of its own.
        bold: bool,
        italic: bool,
        /// Absolute size in logical pixels; 0 keeps the block's size times `size_scale`.
        font_size: u16,
        has_letter_spacing: bool,
        letter_spacing: u16,
    }

    /// What a `ui_rich_text` block did this frame.
    #[derive(Debug, Clone, Copy, Default)]
    struct RichTextOutcome {
        ok: bool,
        focused: bool,
        /// Scalar index of the character a click landed on this frame; -1 when there was no click.
        clicked_scalar: i64,
        /// The text could not be wrapped to its final width yet; draw one more frame.
        relayout: bool,
        /// Scalar index of the character the pointer is over; -1 when it is not over text of this block.
        hovered_scalar: i64,
    }

    /// `SFT::UI::ScrollbarStyle`.
    #[derive(Debug, Clone, Copy)]
    struct ScrollbarStyleDesc {
        idle_thickness: f32,
        hovered_thickness: f32,
        track_color: [f32; 4],
        thumb_color: [f32; 4],
        thumb_hovered_color: [f32; 4],
        thumb_dragging_color: [f32; 4],
        corner_radius: f32,
        margin: f32,
        min_thumb_length: f32,
        /// 0 = when needed, 1 = always visible, 2 = always hidden.
        visibility: u8,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct ScrollAreaOutcome {
        ok: bool,
        vertical_dragging: bool,
        horizontal_dragging: bool,
    }

    /// `SFT::UI::DropdownStyle` (the commonly tuned part).
    #[derive(Debug, Clone, Copy)]
    struct DropdownStyleDesc {
        trigger: ButtonStyleDesc,
        list_background: [f32; 4],
        option_hovered: [f32; 4],
        corner_radius: f32,
        option_padding: u16,
        show_arrow_indicator: bool,
        arrow_color: [f32; 4],
        arrow_font_id: u16,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct DropdownOutcome {
        ok: bool,
        changed: bool,
        selected_index: usize,
    }

    /// `SFT::UI::ColorPickerConfig`.
    #[derive(Debug, Clone, Copy)]
    struct ColorPickerConfigDesc {
        show_color_space_dropdown: bool,
        show_alpha: bool,
        show_preview: bool,
        keyboard_step: f64,
        page_step: f64,
    }

    /// The commonly tuned part of `SFT::UI::ColorPickerStyle`.
    #[derive(Debug, Clone, Copy)]
    struct ColorPickerStyleDesc {
        plane_size: [f32; 2],
        bar_height: f32,
        preview_height: f32,
        color_space_dropdown_height: f32,
        gap: u16,
    }

    /// `SFT::UI::ColorPickerResult`. `color` is straight-alpha sRGB RGBA; `color_space`,
    /// `active_part` and `focused_part` are the numeric values of the engine's enums.
    #[derive(Debug, Clone, Copy, Default)]
    struct ColorPickerOutcome {
        ok: bool,
        color: [f32; 4],
        changed: bool,
        committed: bool,
        cancelled: bool,
        hovered: bool,
        color_space_changed: bool,
        color_space: u8,
        active_part: u8,
        focused_part: u8,
    }

    /// One finger on the screen UI (`UiInput::TouchState`), in the UI's framebuffer pixels.
    #[derive(Debug, Clone, Copy)]
    struct UiTouchDesc {
        id: u64,
        x: f32,
        y: f32,
        delta_x: f32,
        delta_y: f32,
        pressure: f32,
        down: bool,
        pressed: bool,
        released: bool,
        cancelled: bool,
    }

    /// What the fingers did this frame (`UiInput::GestureState`).
    #[derive(Debug, Clone, Copy)]
    struct UiGestureDesc {
        pinch_scale_delta: f32,
        pinch_scale: f32,
        rotation_delta: f32,
        pan_delta_x: f32,
        pan_delta_y: f32,
        swipe_velocity_x: f32,
        swipe_velocity_y: f32,
        taps: u32,
        long_press: bool,
        two_finger_tap: bool,
        center_x: f32,
        center_y: f32,
        fingers: u32,
    }

    /// `SFT::UI::ScrollSettings`.
    #[derive(Debug, Clone, Copy)]
    struct ScrollSettingsDesc {
        click_and_drag_scroll: bool,
        smooth_scrolling: bool,
        smoothing_rate: f32,
        wheel_multiplier: f32,
        touch_drag_scroll: bool,
        touch_slop: f32,
        touch_hold_seconds: f32,
    }

    /// `SFT::UI::MasonryConfig`.
    #[derive(Debug, Clone, Copy)]
    struct MasonryConfigDesc {
        horizontal: bool,
        track_count: u32,
        track_gap: u16,
        item_gap: u16,
    }

    // Rust closure that builds a scroll area's content; see `scroll_content_run`.
    extern "Rust" {
        type ScrollContent;

        /// Called by `ui_scroll_area` while the scroll area's content element is open. `engine` is
        /// the same engine view the widget call was made with.
        fn scroll_content_run(content: &mut ScrollContent, engine: Pin<&mut EngineView>);

        type MasonryContent;

        type HighlightCallback;

        /// Called by `ui_rich_text_edit_live` with the text as it stands *after* this frame's typing was applied, and before the text is
        /// laid out: the spans come back in the same frame, so the styling never trails what was typed.
        fn highlight_run(callback: &mut HighlightCallback, text: &str) -> Vec<RichSpanDesc>;

        /// Called by `ui_masonry` once per item, with the item's index, while its slot is open.
        fn masonry_item_run(content: &mut MasonryContent, index: usize, engine: Pin<&mut EngineView>);
    }

    unsafe extern "C++" {
        include!("sturdy_rs/ui_widgets.hpp");

        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;
        #[namespace = "sturdy_rs::ui"]
        type UiElementDesc = crate::ui::ffi::UiElementDesc;

        /// Per-widget state objects (`ButtonState`, `ToggleState`, `SliderState`,
        /// `TextEditState`, `ScrollAreaState`, `DropdownState`).
        type ButtonStateBox;
        type ToggleStateBox;
        type SliderStateBox;
        type TextEditStateBox;
        type ScrollAreaStateBox;
        type DropdownStateBox;
        type ColorPickerStateBox;

        fn button_state_new() -> UniquePtr<ButtonStateBox>;
        fn toggle_state_new() -> UniquePtr<ToggleStateBox>;
        fn slider_state_new() -> UniquePtr<SliderStateBox>;
        fn text_edit_state_new() -> UniquePtr<TextEditStateBox>;
        fn scroll_area_state_new() -> UniquePtr<ScrollAreaStateBox>;
        fn dropdown_state_new() -> UniquePtr<DropdownStateBox>;
        fn color_picker_state_new() -> UniquePtr<ColorPickerStateBox>;
        /// `SFT::UI::ColorPickerColorSpace` as its numeric value (0 = sRGB .. 13 = OKLCH).
        fn color_picker_state_color_space(state: &ColorPickerStateBox) -> u8;
        fn color_picker_state_set_color_space(state: Pin<&mut ColorPickerStateBox>, color_space: u8);
        /// Name of a color space value, e.g. "sRGB".
        fn color_space_name(color_space: u8) -> String;
        /// Evaluates the engine's easing curve number `kind` (see `sturdy::widgets::Easing`) at `t`.
        fn ease(kind: u8, t: f32) -> f32;
        /// Lays `extents.len()` items out in balanced tracks (a masonry / waterfall layout);
        /// `extents[i]` is item i's size along the flow axis, and its content is built by the
        /// callback.
        fn ui_masonry(
            engine: Pin<&mut EngineView>,
            desc: &UiElementDesc,
            config: &MasonryConfigDesc,
            extents: &[f32],
            content: Box<MasonryContent>,
        ) -> bool;
        /// Scroll behavior of the whole UI context (wheel speed, smoothing, drag-to-scroll).
        fn ui_scroll_settings(engine: &EngineView) -> ScrollSettingsDesc;
        fn ui_set_scroll_settings(engine: Pin<&mut EngineView>, settings: &ScrollSettingsDesc);
        /// Whether a finger or pen (not a mouse) is what drives the screen UI's pointer.
        fn ui_pointer_is_touch(engine: &EngineView) -> bool;
        fn ui_touches(engine: &EngineView) -> Vec<UiTouchDesc>;
        fn ui_gesture(engine: &EngineView) -> UiGestureDesc;
        /// 0 = Auto (size-based), 1 = SDF, 2 = MSDF. Applies from the next frame.
        fn ui_set_text_raster_mode(engine: Pin<&mut EngineView>, mode: u8);
        fn ui_text_raster_mode(engine: &EngineView) -> u8;
        /// The cursor icon the UI wants this frame, as the numeric value of `ui::Cursor`.
        fn ui_desired_cursor(engine: &EngineView) -> u8;
        /// Overrides the cursor icon (numeric `ui::Cursor`) regardless of hover.
        fn ui_force_cursor(engine: Pin<&mut EngineView>, icon: u8);
        fn ui_cursor_management_enabled(engine: &EngineView) -> bool;
        /// When disabled the UI stops choosing a cursor icon (the application manages it).
        fn ui_set_cursor_management_enabled(engine: Pin<&mut EngineView>, enabled: bool);
        fn ui_color_picker(
            engine: &EngineView,
            id: &str,
            desc: &UiElementDesc,
            config: &ColorPickerConfigDesc,
            style: &ColorPickerStyleDesc,
            state: Pin<&mut ColorPickerStateBox>,
            color: [f32; 4],
            keys: &[u8],
            requested_color_space: i32,
            enabled: bool,
        ) -> ColorPickerOutcome;

        fn slider_state_dragging(state: &SliderStateBox) -> bool;
        fn dropdown_state_is_open(state: &DropdownStateBox) -> bool;
        fn dropdown_state_set_open(state: Pin<&mut DropdownStateBox>, open: bool);

        // -- Text edit state accessors (scalar indices are Unicode scalars, not bytes) ----------
        fn text_edit_text(state: &TextEditStateBox) -> String;
        fn text_edit_set_text(state: Pin<&mut TextEditStateBox>, text: &str);
        fn text_edit_caret(state: &TextEditStateBox) -> usize;
        fn text_edit_has_selection(state: &TextEditStateBox) -> bool;
        fn text_edit_selection(state: &TextEditStateBox) -> [usize; 2];
        fn text_edit_selected_text(state: &TextEditStateBox) -> String;
        fn text_edit_focused(state: &TextEditStateBox) -> bool;
        fn text_edit_set_focused(state: Pin<&mut TextEditStateBox>, focused: bool);
        fn text_edit_insert(state: Pin<&mut TextEditStateBox>, text: &str);
        fn text_edit_delete_selection(state: Pin<&mut TextEditStateBox>);
        fn text_edit_select_all(state: Pin<&mut TextEditStateBox>);
        fn text_edit_select_range(state: Pin<&mut TextEditStateBox>, start: usize, end: usize);
        fn text_edit_set_caret(state: Pin<&mut TextEditStateBox>, scalar_index: usize, extend: bool);

        // -- Widgets ------------------------------------------------------------------------------

        /// Opens a button element and **leaves it open** (its children go inside); close it with
        /// `ui_end_element`. Not opened (and `ok == false`) when there is no open UI frame.
        fn ui_button(
            engine: &EngineView,
            desc: &UiElementDesc,
            style: &ButtonStyleDesc,
            state: Pin<&mut ButtonStateBox>,
            enabled: bool,
        ) -> ToggleOutcome;
        fn ui_checkbox(
            engine: &EngineView,
            desc: &UiElementDesc,
            style: &ToggleStyleDesc,
            state: Pin<&mut ToggleStateBox>,
            checked: bool,
            font_id: u16,
            enabled: bool,
        ) -> ToggleOutcome;
        fn ui_radio_button(
            engine: &EngineView,
            desc: &UiElementDesc,
            style: &ToggleStyleDesc,
            state: Pin<&mut ToggleStateBox>,
            selected: bool,
            enabled: bool,
        ) -> ToggleOutcome;
        fn ui_switch_toggle(
            engine: &EngineView,
            desc: &UiElementDesc,
            style: &ToggleStyleDesc,
            state: Pin<&mut ToggleStateBox>,
            on: bool,
            enabled: bool,
        ) -> ToggleOutcome;
        fn ui_slider(
            engine: &EngineView,
            desc: &UiElementDesc,
            config: &SliderConfigDesc,
            style: &SliderStyleDesc,
            state: Pin<&mut SliderStateBox>,
            value: f64,
            enabled: bool,
        ) -> SliderOutcome;
        /// Single-line text input; text/caret/selection live in `state`. Typed text and edit keys
        /// come from the engine's per-tick UI text-input state.
        fn ui_text_input(
            engine: Pin<&mut EngineView>,
            desc: &UiElementDesc,
            style: &TextEditStyleDesc,
            state: Pin<&mut TextEditStateBox>,
            placeholder: &str,
            enabled: bool,
        ) -> TextEditOutcome;
        /// Multi-line text area (a text input with vertical scrolling).
        fn ui_text_area(
            engine: Pin<&mut EngineView>,
            desc: &UiElementDesc,
            style: &TextEditStyleDesc,
            scrollbar: &ScrollbarStyleDesc,
            state: Pin<&mut TextEditStateBox>,
            scroll_state: Pin<&mut ScrollAreaStateBox>,
            placeholder: &str,
            enabled: bool,
        ) -> TextEditOutcome;
        /// A read-only, wrapping, selectable block of rich text: the text in `state` drawn with `spans` (color, font,
        /// size, underline, strikethrough). Reports the character a click landed on (link hit-testing).
        fn ui_rich_text(
            engine: Pin<&mut EngineView>,
            desc: &UiElementDesc,
            style: &TextEditStyleDesc,
            scrollbar: &ScrollbarStyleDesc,
            state: Pin<&mut TextEditStateBox>,
            scroll_state: Pin<&mut ScrollAreaStateBox>,
            spans: &Vec<RichSpanDesc>,
        ) -> RichTextOutcome;
        /// The character of a `ui_rich_text` block under the point (x, y) in layout coordinates, as of the last drawn frame; -1 when the
        /// point is not over text. `boundary` asks for the caret position nearest the point (between two characters) instead of the character
        /// under it. Works for any pointer position, whether or not the block is hovered (drag selection across blocks).
        fn ui_rich_text_char_at(
            engine: &EngineView,
            id: &str,
            style: &TextEditStyleDesc,
            state: &TextEditStateBox,
            spans: &Vec<RichSpanDesc>,
            x: f32,
            y: f32,
            boundary: bool,
        ) -> i64;
        /// How many visual rows each paragraph of a `ui_rich_text` block occupied the last time it was drawn (1 for a paragraph that has
        /// not been laid out); one entry per paragraph (line of text).
        fn ui_rich_text_row_counts(state: &TextEditStateBox) -> Vec<u32>;
        /// An editable text area whose text is drawn with `spans` (a live-preview editor: styled runs over the source text, with the
        /// markup of the blocks being edited shown and the rest hidden).
        fn ui_rich_text_edit(
            engine: Pin<&mut EngineView>,
            desc: &UiElementDesc,
            style: &TextEditStyleDesc,
            scrollbar: &ScrollbarStyleDesc,
            state: Pin<&mut TextEditStateBox>,
            scroll_state: Pin<&mut ScrollAreaStateBox>,
            spans: &Vec<RichSpanDesc>,
            placeholder: &str,
            enabled: bool,
        ) -> TextEditOutcome;
        /// `ui_rich_text_edit`, but the spans come from `highlighter` (called with the text as it is this frame, after typed input is
        /// applied, only when the text or `revision` changed) instead of a list made before the frame's input was known.
        fn ui_rich_text_edit_live(
            engine: Pin<&mut EngineView>,
            desc: &UiElementDesc,
            style: &TextEditStyleDesc,
            scrollbar: &ScrollbarStyleDesc,
            state: Pin<&mut TextEditStateBox>,
            scroll_state: Pin<&mut ScrollAreaStateBox>,
            highlighter: Box<HighlightCallback>,
            revision: u64,
            placeholder: &str,
            enabled: bool,
        ) -> TextEditOutcome;
        // ---- interaction (see `SFT::UI::Context`): double clicks, drag and drop, tweens, popovers ----
        fn ui_double_clicked(id: &str) -> bool;
        fn ui_drag_source(id: &str, payload: u64);
        fn ui_dragging(id: &str) -> bool;
        fn ui_drag() -> DragSnapshot;
        fn ui_drop_target(id: &str) -> DropSnapshot;
        fn ui_set_drag_threshold(distance: f32);
        /// `easing` is the `Easing` enum's value.
        fn ui_tween(id: &str, target: f32, duration: f32, easing: u8) -> f32;
        fn ui_tween_vec4(id: &str, target: [f32; 4], duration: f32, easing: u8) -> [f32; 4];
        fn ui_tween_active(id: &str) -> bool;
        fn ui_any_tween_active() -> bool;
        /// Where a popover of `size` goes against the element `anchor_id` (or the pointer when it has no bounds yet), flipped and shifted
        /// to stay inside the layout.
        fn ui_place_popover(anchor_id: &str, size: [f32; 2], options: &PopoverOptionsDesc) -> PopoverPlacementDesc;
        fn ui_scroll_area(
            engine: Pin<&mut EngineView>,
            id: &str,
            desc: &UiElementDesc,
            style: &ScrollbarStyleDesc,
            state: Pin<&mut ScrollAreaStateBox>,
            enabled: bool,
            content: Box<ScrollContent>,
        ) -> ScrollAreaOutcome;
        /// Dropdown whose options are plain text labels.
        fn ui_dropdown(
            engine: &EngineView,
            id: &str,
            trigger: &UiElementDesc,
            style: &DropdownStyleDesc,
            state: Pin<&mut DropdownStateBox>,
            selected_index: usize,
            options: &Vec<String>,
            font_id: u16,
            font_size: u16,
        ) -> DropdownOutcome;
    }
}

use core::pin::Pin;

use crate::diagnostics::guard;
pub use ffi::EngineView;

/// The per-item builders of a masonry layout, consumed by `ui_masonry`.
pub struct MasonryContent(pub Vec<Box<dyn FnMut(Pin<&mut EngineView>)>>);

fn masonry_item_run(content: &mut MasonryContent, index: usize, engine: Pin<&mut EngineView>) {
    if let Some(build) = content.0.get_mut(index) {
        guard("ui masonry item", move || build(engine));
    }
}

/// Holds the closure that styles an editable text from its current text; see `highlight_run`.
pub struct HighlightCallback(pub Box<dyn FnMut(&str) -> Vec<ffi::RichSpanDesc>>);

fn highlight_run(callback: &mut HighlightCallback, text: &str) -> Vec<ffi::RichSpanDesc> {
    let mut spans = Vec::new();
    guard("ui text highlighter", || spans = (callback.0)(text));
    spans
}

/// Holds the closure that builds a scroll area's content, consumed by `ui_scroll_area`.
pub struct ScrollContent(pub Option<Box<dyn FnOnce(Pin<&mut EngineView>)>>);

fn scroll_content_run(content: &mut ScrollContent, engine: Pin<&mut EngineView>) {
    if let Some(build) = content.0.take() {
        guard("ui scroll content", move || build(engine));
    }
}

// SAFETY: every widget state object is plain owned data (strings, vectors, floats) with no thread
// affinity; each is only touched from the single thread that runs the UI draw hook, and the hook
// closure holding them must be `Send`.
unsafe impl Send for ffi::ButtonStateBox {}
unsafe impl Send for ffi::ToggleStateBox {}
unsafe impl Send for ffi::SliderStateBox {}
unsafe impl Send for ffi::TextEditStateBox {}
unsafe impl Send for ffi::ScrollAreaStateBox {}
unsafe impl Send for ffi::DropdownStateBox {}
unsafe impl Send for ffi::ColorPickerStateBox {}
