//! Per-frame UI overlay bridge: registers a Rust closure that builds one frame of the engine's
//! Clay-style immediate-mode UI (`SFT::UI::Context`, driven through `Engine::UiContext`), plus
//! read-only accessors for pointer/text-input state (`Engine::UiPointerState`/`UiTextInputState`).
//!
//! ## Why this shape, not a `UiOverlayHooks` binding
//!
//! `SFT::Renderer::UiOverlayHooks` (`Renderer/Scene.hpp`) is a pair of `std::function`s --
//! `prepare`/`draw` -- that the engine's own UI renderer fills in from a finished
//! `UI::FrameSnapshot`. Their signatures operate directly on raw RHI types (`RhiDevice`,
//! `CommandEncoder`, `RenderGraph`, `RenderPassEncoder`, buffer/bind-group/texture handles, a
//! render-graph-relative resource list, ...): gpu-resource plumbing only the renderer itself knows
//! how to do, not something a foreign caller is meant to implement. `FFI/src/FFI/Ui.cpp` -- the
//! existing, shipped foreign-caller surface for this subsystem -- confirms this: it never exposes
//! `prepare`/`draw` to its caller either. What a foreign caller actually drives is the declarative
//! element tree that *produces* the `UI::FrameSnapshot` those hooks render from -- `UI::Context`'s
//! `element`/`text`/`hovered`/`clicked`/... calls, sequenced through a begin/end session exactly like
//! `sturdy_ui_begin`/`sturdy_ui_begin_element`/`sturdy_ui_text`/`sturdy_ui_end` in that file.
//!
//! So that is what this module binds, 1:1 with that reference surface: element/text primitives,
//! hover/click/pointer queries, and the pointer/text-input snapshots -- plus images, svg, scroll
//! containers, and focus (this module's own extension beyond the original element/text-only pass;
//! see each item below for the `UI::Context` entry point it wraps). Also bound: the raw
//! stroke/fill/sector draws (`ui_stroke_paths`/`ui_fill_quads`/`ui_fill_sectors`) and
//! custom-shader elements/strokes (`ui_begin_custom_element`/`ui_stroke_custom`), floating/border/
//! alignment/z/cursor element config, and the chart widget (`ui_graph`; the reference FFI's
//! `sturdy_ui_graph_series_*` ring buffer isn't mirrored -- it's just a `VecDeque` in Rust), and
//! editor-style docking (`DockWorkspace`, `ui_dock_*`).
//!
//! ## The draw hook and frame wiring
//!
//! [`ffi::ui_run_frame`] builds one frame: it readies the UI renderer, opens a layout sized to the
//! framebuffer, invokes the registered [`UiDrawHandle`] closure (which calls the element/text
//! primitives below to build the tree), and finishes the layout into a `UI::FrameSnapshot`, handing
//! the result to `UiContext::build_overlay_hooks`. The resulting `Renderer::UiOverlayHooks` is
//! stashed C++-side (`ui_take_pending_overlay_hooks` in `ui.hpp`) until `shim.cpp`'s
//! `RustGameLogic::request_render_frame` collects it via that function and attaches it to the
//! frame's `RenderFrameParameters::ui_overlay` -- that wiring now lives in `shim.cpp`, right after
//! it builds `params` from the Rust `FrameRequest`, so `ui_run_frame` runs and its overlay attaches
//! every frame without any action from `sturdy`-crate callers beyond installing a draw hook.

#[cxx::bridge(namespace = "sturdy_rs::ui")]
pub mod ffi {
    /// Where a font comes from: `kind` 0 = file `path`, 1 = in-memory `bytes`, 2 = installed `family` (with
    /// `bold`/`italic`), 3 = bytes with static lifetime at `static_ptr` for `static_len` bytes (used in place, never
    /// copied), 255 = none (an absent optional font).
    #[derive(Debug, Clone, Default)]
    struct FontSource {
        kind: u8,
        path: String,
        bytes: Vec<u8>,
        static_ptr: u64,
        static_len: u64,
        family: String,
        bold: bool,
        italic: bool,
        /// Variable-font axis settings applied after loading (`wght` 100..900, `wdth`, `slnt`, `opsz`, ...).
        variations: Vec<FontVariation>,
    }

    /// CSS-style font variants (`font-variant-*`), as small integers. For the tri-state ones: 0 = the font's default, 1 = on, 2 = off.
    #[derive(Debug, Clone, Default)]
    struct FontVariantsDesc {
        /// 0 normal, 1 small-caps, 2 all-small-caps, 3 petite-caps, 4 all-petite-caps, 5 unicase, 6 titling-caps.
        caps: u8,
        /// 0 default, 1 lining, 2 oldstyle.
        figure: u8,
        /// 0 default, 1 proportional, 2 tabular.
        spacing: u8,
        /// 0 default, 1 diagonal, 2 stacked.
        fraction: u8,
        ordinal: bool,
        slashed_zero: bool,
        common_ligatures: u8,
        discretionary_ligatures: u8,
        historical_ligatures: u8,
        contextual_alternates: u8,
        kerning: u8,
        /// 0 normal, 1 sub, 2 super.
        position: u8,
        /// 0 default, 1 jis78, 2 jis83, 3 jis90, 4 jis04, 5 simplified, 6 traditional.
        east_asian: u8,
        full_width: bool,
        proportional_width: bool,
        ruby: bool,
        historical_forms: bool,
        stylistic_sets: Vec<u8>,
        /// Character variant numbers, parallel to `character_variant_values`.
        character_variants: Vec<u8>,
        character_variant_values: Vec<u32>,
        swash: u32,
        ornaments: u32,
        annotation: u32,
    }

    /// A font the engine's font manager should assemble (`SFT::Text::StackRequest`).
    #[derive(Debug, Clone, Default)]
    struct FontSpecDesc {
        /// Tried before the role's chain; generic names (`monospace`, `serif`) allowed.
        families: Vec<String>,
        /// `ui`, `world`, `system-ui`, `sans-serif`, `serif`, `monospace`, `emoji`, `symbols`, `math`, `cjk`; empty = `ui`.
        role: String,
        weight: u16,
        italic: bool,
        /// Raw OpenType feature specifications, comma separated (`liga, -calt, ss01, cv05=2, xxxx`), any tag, applied after `variants`.
        features: String,
        /// BCP 47 language; selects regional CJK fonts and `locl` shaping.
        language: String,
        variants: FontVariantsDesc,
        /// `font-variation-settings`: any axis tag, registered or custom.
        variations: Vec<FontVariation>,
        /// Leave the colour emoji font out of the stack (`StackRequest::emoji = false`).
        no_emoji: bool,
        /// Leave the coverage fallbacks (CJK, symbols, other scripts) out (`StackRequest::fallbacks = false`).
        no_fallbacks: bool,
        /// The glyph groups the fallbacks must cover (`latin`, `han`, `thai`, ...); empty = the engine's default list.
        groups: Vec<String>,
        /// Emoji families tried before the manager's emoji chain, for this stack only.
        emoji_families: Vec<String>,
        /// Families attached as fallbacks in this order, before the engine's coverage picks.
        fallback_families: Vec<String>,
    }

    /// `SFT::Text::FontSettings`, the font manager's process-wide configuration.
    #[derive(Debug, Clone, Default)]
    struct FontManagerSettings {
        default_ui_font_family: String,
        default_world_font_family: String,
        emoji_font_family: String,
        extra_search_directories: Vec<String>,
        use_system_fonts: bool,
        /// 0 = Auto, 1 = PreferEmbedded, 2 = PreferSystem.
        cjk_policy: u8,
        /// 0 = PreferEmbedded (bundled Noto Color Emoji first), 1 = PreferSystem.
        emoji_policy: u8,
        /// -1 = from the user's locale, else 0 Simplified, 1 Traditional, 2 Japanese, 3 Korean.
        cjk_variant: i8,
    }

    /// One font face the font manager knows (`SFT::Text::FontFaceInfo`).
    #[derive(Debug, Clone, Default)]
    struct FontFaceDesc {
        /// False when a lookup found nothing; every other field is then empty.
        found: bool,
        family: String,
        subfamily: String,
        legacy_family: String,
        post_script_name: String,
        /// Empty for a bundled font.
        file_path: String,
        face_index: u32,
        weight: u16,
        width: u16,
        weight_min: u16,
        weight_max: u16,
        bold: bool,
        italic: bool,
        monospace: bool,
        /// Has colour glyphs (an emoji font).
        color: bool,
        variable: bool,
        /// Compiled into the engine (Maple Mono, Noto Color Emoji) or registered from memory, rather than a file.
        bundled: bool,
        /// How many code points the face has glyphs for.
        codepoints: u32,
    }

    /// One variation axis of a font.
    #[derive(Debug, Clone, Default)]
    struct FontAxisDetail {
        tag: String,
        /// The font's name for the axis; empty when it has none.
        name: String,
        min_value: f32,
        default_value: f32,
        max_value: f32,
        /// A registered axis (`wght`, `wdth`, `slnt`, `ital`, `opsz`) rather than a custom one.
        registered: bool,
    }

    /// What `ui_register_font_role` made of a request.
    #[derive(Debug, Clone, Default)]
    struct FontRoleResult {
        /// Empty on success.
        error: String,
        /// The UI font id the stack was registered under (`ui_font_for` picks it; `ui_register_font_role` echoes its argument).
        font_id: u16,
        /// The requested weight is heavier than the face found: draw with synthesized bold (`RichSpan::bold`).
        synthetic_bold: bool,
        /// The requested slant has no italic face: draw with synthesized italic (`RichSpan::italic`).
        synthetic_italic: bool,
        /// One line per font in the stack, for logs and settings screens.
        description: String,
        /// Requested features (switched on) the primary font defines nothing for (four-character tags).
        unsupported_features: Vec<String>,
    }

    /// One OpenType feature ("flag") a font defines.
    #[derive(Debug, Clone, Default)]
    struct FontFeatureInfo {
        /// Four-character tag: `liga`, `smcp`, `ss01`, `cv05`, `zero`, ...
        tag: String,
        /// The engine's description of the registered feature ("Standard Ligatures"); empty for an unregistered tag.
        name: String,
        /// The font's own label for the feature (its stylistic set's name); empty when it has none.
        label: String,
        in_gsub: bool,
        in_gpos: bool,
        /// For a character variant, how many alternates the font names; 0 otherwise.
        variants: u32,
    }

    /// One variation axis value (`tag` is four ASCII characters).
    #[derive(Debug, Clone, Default)]
    struct FontVariation {
        tag: String,
        value: f32,
    }

    /// An axis a variable font declares.
    #[derive(Debug, Clone, Default)]
    struct FontAxisInfo {
        tag: String,
        min_value: f32,
        default_value: f32,
        max_value: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum UiSizing {
        /// Shrinks to its content, within `[min, max]`.
        Fit,
        /// Expands to fill the space its parent gives it, within `[min, max]`.
        Grow,
        /// Exactly `value` pixels.
        Fixed,
        /// `value` as a fraction (0.0-1.0) of the parent's own size along this axis.
        Percent,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum UiDirection {
        LeftToRight,
        TopToBottom,
    }

    /// Mirrors `SFT::UI::AlignX`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiAlignX {
        #[default]
        Left,
        Center,
        Right,
    }

    /// Mirrors `SFT::UI::AlignY`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiAlignY {
        #[default]
        Top,
        Center,
        Bottom,
    }

    /// Mirrors `SFT::UI::CursorIcon` (the cursor shown while hovering an element; `Auto` lets the
    /// engine decide).
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiCursor {
        #[default]
        Auto,
        Default,
        Pointer,
        Text,
        Grab,
        Grabbing,
        ResizeHorizontal,
        ResizeVertical,
        ResizeNwse,
        ResizeNesw,
        NotAllowed,
    }

    /// Mirrors `SFT::UI::FloatingAttachTo`. `None` means the element is an ordinary in-flow box.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiFloatingAttachTo {
        #[default]
        None,
        Parent,
        ElementWithId,
        Root,
    }

    /// Mirrors `SFT::UI::FloatingAttachPoint`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiAttachPoint {
        #[default]
        LeftTop,
        LeftCenter,
        LeftBottom,
        CenterTop,
        CenterCenter,
        CenterBottom,
        RightTop,
        RightCenter,
        RightBottom,
    }

    /// Mirrors `SFT::UI::FloatingConfig` — an element positioned out of normal flow (tooltips,
    /// dropdowns, popovers, drag previews), attached by `element_attach_point` to
    /// `parent_attach_point` of its target plus `offset`.
    #[derive(Debug, Clone, Default)]
    struct UiFloating {
        attach_to: UiFloatingAttachTo,
        /// Only meaningful for `attach_to == ElementWithId`.
        parent_id: String,
        element_attach_point: UiAttachPoint,
        parent_attach_point: UiAttachPoint,
        offset: [f32; 2],
        z_index: i16,
        /// Whether the floating element blocks pointer input to what's underneath.
        capture_pointer: bool,
        /// `FloatingClipTo::AttachedParent` when `true`, `None` otherwise.
        clip_to_attached_parent: bool,
    }

    /// Declares one element (a layout box, optionally with a background/border/corner radius).
    /// Mirrors `SturdyUiElement`/`SFT::UI::ElementDecl`.
    #[derive(Debug, Clone)]
    struct UiElementDesc {
        /// Empty means "anonymous" -- `ui_hovered`/`ui_clicked` cannot target an anonymous element.
        id: String,
        width_kind: UiSizing,
        /// Meaning depends on `width_kind`: unused for `Fit`/`Grow`, pixels for `Fixed`, a 0.0-1.0
        /// fraction for `Percent`.
        width_value: f32,
        height_kind: UiSizing,
        height_value: f32,
        /// Limits of a `Fit` or `Grow` axis in pixels; a minimum of 0 and a maximum of 0 or less mean no limit.
        width_min: f32,
        width_max: f32,
        height_min: f32,
        height_max: f32,
        padding_left: u16,
        padding_right: u16,
        padding_top: u16,
        padding_bottom: u16,
        /// Gap between children along `direction`.
        child_gap: u16,
        direction: UiDirection,
        /// Straight-alpha sRGB.
        background: [f32; 4],
        /// Top-left, top-right, bottom-left, bottom-right, in that order.
        corner_radius: [f32; 4],
        /// Clips (and, combined with `clip_vertical`, makes scrollable) this element's overflow
        /// along the horizontal axis. Mirrors `SFT::UI::ClipConfig::horizontal`.
        clip_horizontal: bool,
        /// Same as `clip_horizontal`, vertical axis.
        clip_vertical: bool,
        /// Cut the overflow to the element's own rounded/shaped corners (CSS `overflow: hidden` with `border-radius`).
        clip_follow_corners: bool,
        /// A clip effect (`ui_effect_create` with a clip kind) the element and everything in it is cut to; 0 for none.
        clip_path: u64,
        align_x: UiAlignX,
        align_y: UiAlignY,
        /// Straight-alpha sRGB; a zero-alpha color (the default) draws no border.
        border_color: [f32; 4],
        /// Left, right, top, bottom, then `between_children` (dividers between child elements).
        border_width: [u16; 5],
        floating: UiFloating,
        /// Paint-order tiebreaker among overlapping elements; higher draws on top.
        z: i32,
        /// Width divided by height; 0 leaves the shape to the sizing.
        aspect_ratio: f32,
        cursor: UiCursor,
        /// Shown in the engine's UI debug views; no effect on layout.
        debug_label: String,
        /// A [`UiEffectOutcome::id`] from `ui_effect_create*`, or 0 for none: the element and everything in it is drawn through it.
        effect: u64,
        /// Properties of the element (a glow, or an application's own): how many of the four slots below are used, and for each its id, its weight and six values.
        property_count: u32,
        property_ids: [u32; 4],
        property_weights: [f32; 4],
        property_values: [f32; 24],
        /// Profile of each corner in the order of `corner_radius`: 1 round, 2 squircle, 0 bevel, -1 scoop, +inf square, -inf notch, or
        /// any CSS `superellipse(k)`.
        corner_shape: [f32; 4],
        /// Per-edge border colors and styles (left, right, top, bottom; `border_width` gives the widths) when set.
        /// Edge-aware layout: pad so children stay inside rounded/bevelled/scooped/notched corners.
        inset_for_corners: bool,
        has_border_edges: bool,
        /// Four straight-alpha sRGB floats per edge.
        border_edge_colors: [f32; 16],
        /// 0 solid, 1 dashed, 2 dotted, 3 double, per edge.
        border_edge_styles: [u32; 4],
    }

    /// One color stop of a gradient effect. `space`/`toward_*` are `UI::ColorSpace` / `UI::HueInterpolation` values.
    #[derive(Debug, Clone, Default)]
    struct UiEffectStop {
        color: [f32; 4],
        position: f32,
        space: u32,
        has_toward_next: bool,
        toward_space: u32,
        toward_hue: u32,
    }

    /// A ready-made effect (`Engine/ForeignUiEffects.hpp`, `ForeignUiEffectKind` for what `values`/`color` mean per kind).
    #[derive(Debug, Clone, Default)]
    struct UiEffectSpec {
        kind: u32,
        values: [f32; 16],
        /// How many of `values` are set (the clip polygon reads it).
        value_count: u32,
        /// A renderer texture id, for the image mask.
        texture: u64,
        color: [f32; 4],
        color_space: u32,
        interpolation_space: u32,
        interpolation_hue: u32,
        stops: Vec<UiEffectStop>,
    }

    /// One stop of the gradient maker: its place, and how the gradient travels from it to the next stop. `space`, `interpolation_*`
    /// and `easing` are `UI::ColorSpace`, `UI::HueInterpolation` and `UI::Effects::GradientEasing` values.
    #[derive(Debug, Clone, Default)]
    struct UiGradientStop {
        color: [f32; 4],
        position: f32,
        space: u32,
        has_interpolation: bool,
        interpolation_space: u32,
        interpolation_hue: u32,
        easing: u32,
        bezier: [f32; 4],
        midpoint: f32,
    }

    /// A node of a point-based gradient (bilinear corner, triangle vertex, freeform point, mesh intersection).
    #[derive(Debug, Clone, Default)]
    struct UiGradientNode {
        color: [f32; 4],
        space: u32,
        position: [f32; 2],
        has_tangent_u: bool,
        tangent_u: [f32; 2],
        has_tangent_v: bool,
        tangent_v: [f32; 2],
    }

    /// The gradient maker with every shape and option (`SFT::Engine::ForeignUiGradientSpec`; `shape`, `spread` and `noise_kind` are
    /// `UI::Effects::GradientShape` / `GradientSpread` / `GradientNoiseKind` values).
    #[derive(Debug, Clone, Default)]
    struct UiGradientSpec {
        shape: u32,
        spread: u32,
        interpolation_space: u32,
        interpolation_hue: u32,
        angle: f32,
        center: [f32; 2],
        radius: f32,
        radii: [f32; 2],
        rotation: f32,
        two_point: bool,
        start: [f32; 2],
        end: [f32; 2],
        power: f32,
        epsilon: f32,
        mesh_rows: u32,
        mesh_columns: u32,
        reach_px: f32,
        max_size_px: u32,
        clockwise: bool,
        alpha_only: bool,
        dither: f32,
        noise_kind: u32,
        noise_scale: f32,
        noise_amplitude: f32,
        noise_octaves: u32,
        noise_seed: u32,
        noise_warp: bool,
        stops: Vec<UiGradientStop>,
        nodes: Vec<UiGradientNode>,
    }

    #[derive(Debug, Clone)]
    struct UiEffectOptions {
        composite: u32,
        opacity: f32,
        outset: [f32; 4],
        clip_to_bounds: bool,
        layer: u32,
        content_mip_levels: u32,
    }

    #[derive(Debug, Clone, Default)]
    struct UiEffectInput {
        kind: u32,
        pass: u32,
        texture: u64,
        base_mip: u32,
        mip_count: u32,
    }

    /// One pass of a custom effect.
    #[derive(Debug, Clone, Default)]
    struct UiEffectPassDesc {
        label: String,
        shader_path: String,
        module_name: String,
        fragment_entry_point: String,
        inputs: Vec<UiEffectInput>,
        linear_filter: bool,
        linear_mips: bool,
        separate_mag_filter: bool,
        linear_mag_filter: bool,
        address: u32,
        separate_address_v: bool,
        address_v: u32,
        lod_bias: f32,
        min_lod: f32,
        max_lod: f32,
        max_anisotropy: f32,
        output_format: u32,
        output_scale: f32,
        output_mip_levels: u32,
        output_mip_filter: u32,
        parameters: Vec<u8>,
    }

    /// One retained UI node (`Engine/ForeignUiNodes.hpp`). `parent_index`/`parent_generation` of 0/0 mean a root.
    #[derive(Debug, Clone)]
    struct UiNodeDesc {
        element: UiElementDesc,
        text: String,
        text_style: UiTextStyle,
        order: i32,
        visible: bool,
        parent_index: u32,
        parent_generation: u32,
    }

    /// The debug view's colors (`SFT::UI::DebugViewTheme`), sixteen straight-alpha sRGB colors of four floats each, in this order: surface,
    /// surface_alt, muted, text, selected_row, highlight, close, warning, then the tags: border, floating, scroll, aspect, image, text,
    /// custom, shared.
    #[derive(Debug, Clone)]
    struct UiDebugViewTheme {
        colors: [f32; 64],
    }

    /// A UI tree's description (`SFT::Engine::UiTreeDesc` without the builder). `target_kind`: 0 a window (`window` 0 = the primary
    /// one), 1 an off-screen render target (`offscreen_target`), 2 headless (laid out at `headless_width` x `headless_height`).
    /// `rebuild`: 0 every update, 1 only when dirty, 2 at `rebuild_hz`.
    #[derive(Debug, Clone, Default)]
    struct UiTreeDescInfo {
        name: String,
        target_kind: u32,
        window: u64,
        offscreen_target: u64,
        headless_width: u32,
        headless_height: u32,
        rebuild: u32,
        rebuild_hz: f32,
        layer: i32,
        raw_pixels: bool,
        content_scale: f32,
        hdr_reference_white_scale: f32,
        window_input: bool,
        clear_color: [f32; 4],
        build_budget_ms: f32,
        hit_test_fixed: bool,
        parallel_build: bool,
    }

    /// What a tree's builder is told about the layout it is building.
    #[derive(Debug, Clone, Default)]
    struct UiTreeFrameInfo {
        entity_index: u32,
        entity_generation: u32,
        width: f32,
        height: f32,
        delta_seconds: f32,
        build_index: u64,
    }

    /// Result of a tree call. `flag` carries the yes/no answer of the query calls.
    #[derive(Debug, Clone, Default)]
    struct UiTreeOutcome {
        ok: bool,
        index: u32,
        generation: u32,
        flag: bool,
        value: u64,
        message: String,
    }

    #[derive(Debug, Clone, Default)]
    struct UiTreeStatsInfo {
        ok: bool,
        builds: u64,
        skipped: u64,
        over_budget: u64,
        failed_builds: u64,
        target_renders: u64,
        last_build_ms: f64,
        max_build_ms: f64,
        last_width: f32,
        last_height: f32,
        last_error: String,
        message: String,
    }

    /// Result of a node call. `index`/`generation` name the node for spawn.
    #[derive(Debug, Clone, Default)]
    struct UiNodeOutcome {
        ok: bool,
        index: u32,
        generation: u32,
        hovered: bool,
        clicked: bool,
        message: String,
    }

    /// Result of an effect call: on failure `message` says why; `id` is the new effect for the create calls.
    #[derive(Debug, Clone, Default)]
    struct UiEffectOutcome {
        ok: bool,
        id: u64,
        message: String,
    }

    /// `SFT::Renderer::TextureHandle` (a Renderer-registry index, `{ value: u64 }`), as accepted by
    /// [`ui_image`]/[`ui_svg`]. Get one from `sturdy_rs::assets::assets_texture_handle` (a texture
    /// asset already loaded through `AssetManager`) or from [`ui_load_svg`] (a rasterized SVG,
    /// which is not an `AssetManager` entry at all -- see that function's doc comment).
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    struct UiTexture {
        value: u64,
    }

    /// Outcome of [`ui_load_svg`]. No structured error code (unlike `sturdy_rs::assets`'s
    /// `AssetErrorCode` outcomes) -- `UiSvgCache::resolve` reports failure as a generic
    /// `AssetError` and the one case its own doc comment calls out by name
    /// (`AssetErrorCode::DecodeFailure`) is already obvious from context, so a message string
    /// covers this without pulling `sturdy_rs::assets`'s enum into this bridge.
    #[derive(Debug, Clone, Default)]
    struct UiSvgOutcome {
        ok: bool,
        message: String,
        texture: UiTexture,
    }

    /// Mirrors `SFT::UI::Context::ScrollMetrics`, as reported by [`ui_scroll_metrics`].
    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct UiScrollMetrics {
        /// Whether a clipped element with this id was part of the last finished frame -- every
        /// other field is meaningless (zeroed) when this is `false`.
        found: bool,
        offset: [f32; 2],
        content_size: [f32; 2],
        container_size: [f32; 2],
        /// Whether the container actually scrolls (has overflow) along each axis.
        horizontal: bool,
        vertical: bool,
    }

    /// Mirrors `SFT::UI::StrokeCapKind`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum UiStrokeCap {
        Round,
        Butt,
        Square,
    }

    /// Mirrors `SFT::UI::StrokeJoinKind`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    enum UiStrokeJoin {
        Round,
        Miter,
        Bevel,
    }

    /// Mirrors `SFT::UI::StrokeStyle`. `dash_length == 0` means a solid line.
    #[derive(Debug, Clone, Copy)]
    struct UiStrokeStyle {
        /// Straight-alpha sRGB.
        color: [f32; 4],
        width: f32,
        feather_px: f32,
        dash_length: f32,
        dash_gap: f32,
        cap: UiStrokeCap,
        join: UiStrokeJoin,
        snap_to_pixel_grid: bool,
        glow_intensity: f32,
    }

    /// One polyline for [`ui_stroke_paths`]. `points` is flattened `x, y` pairs in the stroked
    /// element's own local space (relative to its top-left), resolved to absolute pixels when the
    /// frame's layout finishes.
    #[derive(Debug, Clone)]
    struct UiStrokePath {
        points: Vec<f32>,
        style: UiStrokeStyle,
    }

    /// Mirrors `SFT::UI::StrokeGradient`. `colors` is flattened straight-alpha RGBA in `space`, one per entry of `positions`
    /// (0..1 along the ramp). `mode`: 1 = along the path, 2 = across the stroke. `space`/`hue` are `UI::ColorSpace` /
    /// `UI::HueInterpolation` values.
    #[derive(Debug, Clone)]
    struct UiStrokeGradient {
        mode: u32,
        colors: Vec<f32>,
        positions: Vec<f32>,
        /// The space `colors` are written in.
        space: u32,
        /// The space (and hue method) the stops are mixed in.
        interpolation_space: u32,
        hue: u32,
        /// Along: the arc length in pixels the ramp spans; 0 = the whole path.
        length_px: f32,
        /// Along: start the ramp over when it reaches 1.
        repeat: bool,
    }

    /// Mirrors `SFT::UI::FillQuad` (element-local `position`/`size`).
    #[derive(Debug, Clone, Copy)]
    struct UiFillQuad {
        position: [f32; 2],
        size: [f32; 2],
        color: [f32; 4],
        /// Top-left, top-right, bottom-left, bottom-right.
        corner_radius: [f32; 4],
    }

    /// Mirrors `SFT::UI::Sector` — an annular "pie slice". Angles in radians; element-local
    /// `center`.
    #[derive(Debug, Clone, Copy)]
    struct UiSector {
        center: [f32; 2],
        inner_radius: f32,
        outer_radius: f32,
        start_angle: f32,
        end_angle: f32,
        color: [f32; 4],
        feather_px: f32,
    }

    /// Mirrors `SFT::UI::CustomShaderRef` — a Slang file supplying `vertexMain` (built via
    /// `Shaders/sturdy_common.slang`'s `uiQuadClipPosition()` for [`ui_begin_custom_element`], or
    /// `uiStrokeSegmentClipPosition()` for [`ui_stroke_custom`]) and a fragment entry point.
    /// `push_constants` is appended after the engine-written prefix (`UiElementConstants`, 32
    /// bytes / `CustomStrokeElementConstants`, 48 bytes); the total must equal the shader's own
    /// reflected push-constant size, or the UI renderer refuses to draw it.
    #[derive(Debug, Clone)]
    struct UiCustomShader {
        shader_path: String,
        module_name: String,
        /// Empty means the engine default, `"fragmentMain"`.
        fragment_entry_point: String,
        push_constants: Vec<u8>,
    }

    /// Mirrors `SFT::UI::GraphType`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiGraphType {
        #[default]
        Line,
        Area,
        Bar,
        Scatter,
        Pie,
    }

    /// Mirrors `SFT::UI::BarStackMode`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiBarStackMode {
        #[default]
        Grouped,
        Stacked,
    }

    /// Mirrors `SFT::UI::ScaleKind` minus `Custom` (its forward/inverse are `std::function`s,
    /// which don't cross this bridge).
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiScaleKind {
        #[default]
        Linear,
        Log,
        Symlog,
    }

    /// Mirrors `SFT::UI::AxisConfig` minus its `std::function` hooks (custom scale transform,
    /// tick-label formatter). `has_min`/`has_max` carry the C++ `optional`s (unset = autoscale).
    #[derive(Debug, Clone)]
    struct UiGraphAxis {
        scale: UiScaleKind,
        log_base: f64,
        symlog_linear_threshold: f64,
        has_min: bool,
        min: f64,
        has_max: bool,
        max: f64,
        autoscale_padding_percent: f32,
        target_tick_count: u32,
        show_gridlines: bool,
        show_minor_gridlines: bool,
        axis_color: [f32; 4],
        gridline_color: [f32; 4],
        minor_gridline_color: [f32; 4],
        title: String,
        is_categorical: bool,
        categories: Vec<String>,
    }

    /// Mirrors `SFT::UI::SeriesRef` (owning its data here; the C++ side borrows it for the call).
    #[derive(Debug, Clone)]
    struct UiGraphSeries {
        name: String,
        x: Vec<f64>,
        y: Vec<f64>,
        color: [f32; 4],
        line_width: f32,
        feather_px: f32,
        area_fill_opacity: f32,
        marker_radius: f32,
        glow_intensity: f32,
    }

    /// Mirrors `SFT::UI::PieSlice`.
    #[derive(Debug, Clone)]
    struct UiPieSlice {
        name: String,
        value: f64,
        color: [f32; 4],
    }

    /// Mirrors `SFT::UI::GraphDesc` (`pie_style` flattened into `pie_*`).
    #[derive(Debug, Clone)]
    struct UiGraphDesc {
        graph_type: UiGraphType,
        x_axis: UiGraphAxis,
        y_axis: UiGraphAxis,
        series: Vec<UiGraphSeries>,
        bar_stack_mode: UiBarStackMode,
        bar_group_gap_fraction: f32,
        bar_series_gap_fraction: f32,
        pie_slices: Vec<UiPieSlice>,
        pie_hole_ratio: f32,
        pie_start_angle_degrees: f32,
        pie_gap_degrees: f32,
        pie_feather_px: f32,
        background: [f32; 4],
        corner_radius: [f32; 4],
        /// Left, bottom, top, right.
        axis_margins: [f32; 4],
        font_id: u16,
        label_font_size: u16,
        title_font_size: u16,
        show_legend: bool,
    }

    /// Mirrors `SFT::UI::Docking::DockDropZone`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    enum UiDockZone {
        #[default]
        Center,
        Left,
        Right,
        Top,
        Bottom,
    }

    /// Mirrors `optional<SFT::UI::Docking::DockPlacement>`: `has_placement == false` lets the
    /// workspace pick (the focused leaf, else the root).
    #[derive(Debug, Clone, Copy, Default)]
    struct UiDockPlacement {
        has_placement: bool,
        /// A `DockNodeId`, e.g. from [`ui_dock_focused_leaf`].
        target_node: u32,
        zone: UiDockZone,
    }

    /// Mirrors `SFT::UI::Docking::DockActiveTabDragSnapshot`: a tab drag in progress.
    #[derive(Debug, Clone, Default)]
    struct UiDockTabDrag {
        panel: String,
        source_leaf: u32,
        /// Pointer position in the workspace's own coordinate space.
        pointer: [f32; 2],
    }

    /// Mirrors `SFT::UI::Docking::DockPanelDesc`.
    #[derive(Debug, Clone, Default)]
    struct UiDockPanelInfo {
        title: String,
        closable: bool,
    }

    /// Mirrors `SFT::UI::Docking::DockWorkspaceEvents` from one [`ui_dock_end_frame`]. The
    /// workspace doesn't act on these itself -- a tear-off request means "the user dragged this
    /// panel out", a close request "the user clicked its close button"; the caller decides.
    #[derive(Debug, Clone, Default)]
    struct UiDockEvents {
        tear_off_panels: Vec<String>,
        /// Workspace-local drop position of each tear-off, flattened `x, y` pairs parallel to
        /// `tear_off_panels`.
        tear_off_positions: Vec<f32>,
        close_requests: Vec<String>,
    }

    /// Mirrors `SturdyUiTextStyle`/`SFT::UI::TextStyle`.
    #[derive(Debug, Clone, Copy)]
    struct UiTextStyle {
        /// Straight-alpha sRGB.
        color: [f32; 4],
        font_id: u16,
        font_size: u16,
        letter_spacing: u16,
        /// 0 = the font's own line height.
        line_height: u16,
        /// 0 = wrap at words, 1 = only at newlines, 2 = never wrap.
        wrap_mode: u8,
        /// 0 = left, 1 = center, 2 = right.
        alignment: u8,
        /// Bits: 1 underline, 2 overline, 4 line-through.
        decoration_lines: u32,
        /// 0 solid, 1 dashed, 2 dotted, 3 double.
        decoration_style: u32,
        /// Pixels; 0 = from the font size.
        decoration_thickness: f32,
        has_decoration_color: bool,
        decoration_color: [f32; 4],
        shadow_enabled: bool,
        shadow_offset: [f32; 2],
        shadow_color: [f32; 4],
        /// Thickened / slanted glyphs for a face with no bold / italic of its own.
        synthetic_bold: bool,
        synthetic_italic: bool,
    }

    /// Read-only snapshot of `Engine::UiPointerState` (`UI::PointerState` plus the `consumed` flag),
    /// independent of whether a UI frame is currently open.
    #[derive(Debug, Clone, Copy, Default)]
    struct UiPointerSnapshot {
        position: [f32; 2],
        down: bool,
        pressed_this_frame: bool,
        released_this_frame: bool,
        cancelled_this_frame: bool,
        /// Whether `press_position` holds a meaningful value (set when `pressed_this_frame` most
        /// recently became true and cleared on release/cancel).
        has_press_position: bool,
        press_position: [f32; 2],
        /// Which press of a run the press edge of this frame is: 1 single, 2 double, 3 triple; 0 on any other frame.
        click_count: u8,
        scroll_delta: [f32; 2],
        /// Something in the UI tree claimed the pointer this frame -- a game should not also react
        /// to it as world input.
        consumed: bool,
    }

    /// Read-only snapshot of `Engine::UiTextInputState` for this tick.
    #[derive(Debug, Clone, Default)]
    struct UiTextInputSnapshot {
        /// Committed UTF-8 text typed this tick (after IME composition finishes, if any).
        typed_text: String,
        composing: bool,
        /// In-progress IME composition text; meaningful only while `composing`.
        composition_text: String,
    }

    /// Result of [`ui_element_bounds`]: the element's rectangle from the last laid-out frame.
    #[derive(Debug, Clone, Copy, Default)]
    struct UiBounds {
        found: bool,
        position: [f32; 2],
        size: [f32; 2],
    }

    extern "Rust" {
        type UiTreeBuilderHandle;
        type UiTreeDirtyHandle;

        /// Builds one layout of a UI tree. Runs inside the tree's own layout (on the update thread, or a worker for a parallel tree), with
        /// the element/text primitives below bound to it; the returned flag asks for another rebuild next update.
        fn ui_invoke_tree_builder(handle: &mut UiTreeBuilderHandle, engine: Pin<&mut EngineView>, frame: &UiTreeFrameInfo) -> bool;
        /// A tree's dirty check: true marks it dirty for this update.
        fn ui_invoke_tree_dirty(handle: &mut UiTreeDirtyHandle) -> bool;
    }

    extern "Rust" {
        type UiDrawHandle;

        /// Builds one frame of UI by calling the element/text primitives below. Invoked from inside
        /// `ui_run_frame`, between the layout being opened and finished -- calling any of the
        /// `ui_begin_element`/`ui_end_element`/`ui_text`/`ui_hovered`/`ui_clicked`/`ui_pointer_*`
        /// functions outside of this callback has no open session to act on.
        fn ui_invoke_draw_hook(handle: &mut UiDrawHandle, engine: Pin<&mut EngineView>);
    }

    unsafe extern "C++" {
        include!("sturdy_rs/ui.hpp");

        /// `SFT::Engine::Engine`; reused from the root bridge rather than redeclared. The
        /// `#[namespace]` override matches this bridge's own type to the root bridge's actual
        /// identity (`sturdy_rs::EngineView`, not `sturdy_rs::ui::EngineView`) so
        /// `verify_extern_type` accepts it at Rust compile time.
        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;

        /// Installs (or replaces) the process-wide per-frame UI draw hook.
        fn ui_set_draw_hook(hook: Box<UiDrawHandle>);
        /// Removes whatever hook is currently registered; `ui_run_frame` becomes a no-op again.
        fn ui_clear_draw_hook();

        /// Loads a font file from `path` and registers it under `font_id`, for later use as
        /// `UiTextStyle::font_id`. Safe to call before the UI renderer exists -- the registration is
        /// replayed automatically once it does. Returns `false` on read/parse failure.
        /// Registers a font from the text registry (`sturdy_sys::text`) as UI font `font_id`,
        /// without copying it. The font must stay loaded while the UI runs.
        fn ui_register_text_font(registry_font_id: u64, font_id: u16) -> bool;
        fn ui_register_font(engine: Pin<&mut EngineView>, path: &str, font_id: u16) -> bool;
        /// Registers (or replaces, live) UI font `font_id` as a stack: a primary font, an optional color emoji
        /// font (`kind == 255` = none) and fallbacks tried in order for missing codepoints. Returns an empty string
        /// on success, else the reason. Text using the id re-shapes on the next frame.
        fn ui_register_font_stack(
            engine: Pin<&mut EngineView>,
            font_id: u16,
            primary: &FontSource,
            emoji: &FontSource,
            fallbacks: &Vec<FontSource>,
            features: &str,
        ) -> String;
        fn ui_unregister_font(engine: Pin<&mut EngineView>, font_id: u16);
        /// Registers (or replaces, live) UI font `font_id` as a stack built by the engine's font manager: the first of `families` that is
        /// installed or bundled (generic names such as `monospace` allowed), else the role's own chain (`role`: `ui`, `system-ui`, `sans-serif`,
        /// `serif`, `monospace`, `emoji`, `symbols`, `math`, `cjk`), at CSS `weight` and slant, with the system's colour emoji and fallbacks for
        /// every script the primary lacks attached. `error` is empty on success.
        fn ui_register_font_role(engine: Pin<&mut EngineView>, font_id: u16, spec: &FontSpecDesc) -> FontRoleResult;
        /// Like `ui_register_font_role`, but the engine picks the UI font id (from a private range, the same id for the same `spec` every time)
        /// and returns it in `font_id`. This is the per-run `<font>` element: any run of text can have its own font, weight, features and
        /// variations without the caller managing ids.
        fn ui_font_for(engine: Pin<&mut EngineView>, spec: &FontSpecDesc) -> FontRoleResult;
        /// The OpenType features the primary font of the stack `spec` describes defines (custom, font-specific tags included), optionally
        /// narrowed to a script (`Latn`, `Arab`, `Hani`; empty = all) and language (BCP 47; empty = default). `error` is set on failure.
        fn ui_font_features(spec: &FontSpecDesc, script: &str, language: &str, error: &mut String) -> Vec<FontFeatureInfo>;
        /// The script tags the primary font has layout features for.
        fn ui_font_scripts(spec: &FontSpecDesc, error: &mut String) -> Vec<String>;
        /// The variation axes of the primary font, registered and custom.
        fn ui_font_axes(spec: &FontSpecDesc, error: &mut String) -> Vec<FontAxisDetail>;
        /// Gives the embedded default font (font id 0 until an application registers its own) a colour emoji font (`kind == 255` = none) and one
        /// fallback font for the codepoints it lacks (CJK, symbols). Returns an empty string on success, else the reason.
        fn ui_set_default_font_fallbacks(engine: Pin<&mut EngineView>, emoji: &FontSource, fallback: &FontSource) -> String;
        /// Whether the UI may draw its textures through one descriptor table (on by default; only takes effect where the
        /// device supports it). A change rebuilds the UI renderer on the next frame.
        fn ui_set_bindless_textures(enabled: bool);
        fn ui_bindless_textures() -> bool;
        /// Every installed font family name (sorted, unique). The first call scans the system font directories.
        fn ui_system_font_families() -> Vec<String>;

        /// The font manager's settings (`FontManager::settings`).
        fn font_manager_settings() -> FontManagerSettings;
        /// Replaces the settings (`FontManager::configure`); stacks built from now on follow them, already registered UI fonts keep theirs.
        fn font_manager_configure(settings: &FontManagerSettings);
        /// Overrides the families tried for a role (`ui`, `emoji`, `cjk`, ...) ahead of its defaults. Returns an error for an unknown role.
        fn font_manager_set_role_families(role: &str, families: &Vec<String>) -> String;
        /// Overrides the families tried to cover a glyph group (`thai`, `han`, ...). Returns an error for an unknown group.
        fn font_manager_set_group_families(group: &str, families: &Vec<String>) -> String;
        /// Adds a font file, or every font in a directory, to the catalog; returns how many faces were added.
        fn font_manager_register_font_path(path: &str) -> usize;
        /// Adds a font held in memory (the bytes are copied and kept for the life of the process); returns how many faces were added.
        fn font_manager_register_font_bytes(bytes: &[u8]) -> usize;
        /// Adds a font whose bytes live for the whole program (`kind 3` of `FontSource`: read in place, never copied).
        fn font_manager_register_font_static(static_ptr: u64, static_len: u64) -> usize;
        /// Starts scanning the system's fonts on a background thread.
        fn font_manager_prewarm();
        /// Every face available: bundled, registered and (unless disabled) the system's.
        fn font_manager_faces() -> Vec<FontFaceDesc>;
        /// The directories scanned for fonts on this machine.
        fn font_manager_search_directories() -> Vec<String>;
        /// The face a role resolves to for the given style; `found` is false when the role has no font here.
        fn font_manager_resolve_role(role: &str, weight: u16, italic: bool, error: &mut String) -> FontFaceDesc;
        /// The face that draws a glyph group.
        fn font_manager_resolve_group(group: &str, weight: u16, italic: bool, error: &mut String) -> FontFaceDesc;
        /// The face a family name (or generic name) names, nearest in style.
        fn font_manager_find_face(family: &str, weight: u16, italic: bool) -> FontFaceDesc;
        /// The Han form in effect: 0 Simplified, 1 Traditional, 2 Japanese, 3 Korean.
        fn font_manager_cjk_variant() -> u8;
        /// The variation axes of the font `source` names (empty for a static font); `error` is set on load failure.
        fn ui_font_variation_axes(source: &FontSource, error: &mut String) -> Vec<FontAxisInfo>;

        /// Builds one overlay UI frame: readies the UI renderer, opens a layout sized to
        /// `framebuffer_width` x `framebuffer_height`, invokes the registered draw hook (if any),
        /// and finishes the layout. Returns `false` (nothing drawn) when the UI renderer isn't ready
        /// yet or no hook is registered -- calling this unconditionally every frame is fine.
        fn ui_run_frame(
            engine: Pin<&mut EngineView>,
            framebuffer_width: u32,
            framebuffer_height: u32,
            delta_seconds: f64,
            /// The surface's current HDR state (not the startup config), so a live toggle rebuilds the UI renderer.
            hdr_output: bool,
        ) -> bool;

        /// Opens a new element scope as a child of whichever element is currently open (the layout
        /// root, if none is). Must be balanced by a matching `ui_end_element` before the frame ends.
        /// Only meaningful from inside the draw hook. Returns `false` if there is no open frame.
        fn ui_begin_element(desc: &UiElementDesc) -> bool;
        /// Builds a ready-made UI effect.
        fn ui_effect_create(spec: &UiEffectSpec, options: &UiEffectOptions) -> UiEffectOutcome;
        /// Builds a gradient with the gradient maker: every shape, any number of stops.
        fn ui_effect_create_gradient(spec: &UiGradientSpec, options: &UiEffectOptions) -> UiEffectOutcome;
        /// Starts a custom effect with no passes.
        fn ui_effect_create_custom(name: &str, options: &UiEffectOptions) -> UiEffectOutcome;
        fn ui_effect_add_pass(effect: u64, pass: &UiEffectPassDesc) -> UiEffectOutcome;
        fn ui_effect_set_options(effect: u64, options: &UiEffectOptions) -> UiEffectOutcome;
        fn ui_effect_release(effect: u64) -> UiEffectOutcome;
        /// Retained UI nodes: entities carrying one layout element each. Between updates only (never inside the draw hook).
        fn ui_node_spawn(engine: Pin<&mut EngineView>, node: &UiNodeDesc) -> UiNodeOutcome;
        fn ui_node_update(engine: Pin<&mut EngineView>, index: u32, generation: u32, node: &UiNodeDesc) -> UiNodeOutcome;
        fn ui_node_destroy(engine: Pin<&mut EngineView>, index: u32, generation: u32, recursive: bool) -> UiNodeOutcome;
        fn ui_node_state(engine: Pin<&mut EngineView>, index: u32, generation: u32) -> UiNodeOutcome;
        fn ui_node_touch();
        /// UI trees (`SFT::Engine::UiTree`): layouts drawn over a window, into an off-screen render target (in-world panels, UI as a texture)
        /// or nowhere (headless). The builder runs once per layout with the primitives below bound to the tree.
        fn ui_tree_spawn(
            engine: Pin<&mut EngineView>,
            desc: &UiTreeDescInfo,
            builder: Box<UiTreeBuilderHandle>,
            dirty: Box<UiTreeDirtyHandle>,
            has_dirty: bool,
        ) -> UiTreeOutcome;
        fn ui_tree_set_builder(engine: Pin<&mut EngineView>, index: u32, generation: u32, builder: Box<UiTreeBuilderHandle>) -> UiTreeOutcome;
        fn ui_tree_set_target(
            engine: Pin<&mut EngineView>,
            index: u32,
            generation: u32,
            target_kind: u32,
            window: u64,
            offscreen_target: u64,
            headless_width: u32,
            headless_height: u32,
        ) -> UiTreeOutcome;
        fn ui_tree_set_rebuild_policy(engine: Pin<&mut EngineView>, index: u32, generation: u32, policy: u32, rebuild_hz: f32) -> UiTreeOutcome;
        fn ui_tree_set_layer(engine: Pin<&mut EngineView>, index: u32, generation: u32, layer: i32) -> UiTreeOutcome;
        /// `value` of the outcome is the layer.
        fn ui_tree_layer(engine: Pin<&mut EngineView>, index: u32, generation: u32) -> UiTreeOutcome;
        fn ui_tree_request_rebuild(engine: Pin<&mut EngineView>, index: u32, generation: u32) -> UiTreeOutcome;
        /// Feeds an off-screen tree's pointer: `u`/`v` are 0..1 across the target; `has_uv` false means the pointer left it.
        fn ui_tree_point_at(engine: Pin<&mut EngineView>, index: u32, generation: u32, has_uv: bool, u: f32, v: f32, down: bool) -> UiTreeOutcome;
        fn ui_tree_scroll(engine: Pin<&mut EngineView>, index: u32, generation: u32, dx: f32, dy: f32) -> UiTreeOutcome;
        fn ui_tree_add_text(engine: Pin<&mut EngineView>, index: u32, generation: u32, text: &str) -> UiTreeOutcome;
        /// `flag` of the outcome: whether the tree's elements took the pointer this frame.
        fn ui_tree_pointer_consumed(engine: Pin<&mut EngineView>, index: u32, generation: u32) -> UiTreeOutcome;
        fn ui_tree_stats(engine: Pin<&mut EngineView>, index: u32, generation: u32) -> UiTreeStatsInfo;
        /// `value` of the outcome: how many trees the engine laid out at its last build.
        fn ui_tree_count(engine: Pin<&mut EngineView>) -> UiTreeOutcome;
        /// Renders every off-screen tree that has a new frame; `value` of the outcome: how many were rendered.
        fn ui_tree_render_targets(engine: Pin<&mut EngineView>) -> UiTreeOutcome;
        /// Removes a tree (its builder is dropped once any layout in flight is done).
        fn ui_tree_destroy(engine: Pin<&mut EngineView>, index: u32, generation: u32) -> UiTreeOutcome;
        /// Spawns a headless-or-window UI tree that lays out the nodes under `root` when one changes. `window_target`: 0 = the primary
        /// window; `offscreen_target` non-zero targets that off-screen render target instead.
        fn ui_node_tree_spawn(
            engine: Pin<&mut EngineView>,
            root_index: u32,
            root_generation: u32,
            name: &str,
            layer: i32,
            offscreen_target: u64,
        ) -> UiNodeOutcome;
        /// Closes the innermost element opened by `ui_begin_element`. Returns `false` if there is no
        /// open frame or no open element to close.
        fn ui_end_element() -> bool;
        /// Adds a text leaf as a child of the currently open element. Returns `false` if there is no
        /// open frame.
        fn ui_text(text: &str, style: &UiTextStyle) -> bool;

        /// Adds an image leaf (a texture already loaded via `AssetManager`, resolved to a
        /// `Renderer::TextureHandle` with `sturdy_rs::assets::assets_texture_handle`) as a child of
        /// the currently open element, sized/positioned by `desc` same as `ui_begin_element`.
        /// Mirrors `SFT::UI::Context::image`. Returns `false` if there is no open frame.
        fn ui_image(desc: &UiElementDesc, texture: UiTexture) -> bool;
        /// `ui_image` with nearest-neighbor sampling when `nearest` (pixel art scales crisply).
        fn ui_image_sampled(desc: &UiElementDesc, texture: UiTexture, nearest: bool) -> bool;
        /// An image with CSS `object-fit` / `object-position`: `fit` is 0 fill, 1 contain, 2 cover, 3 none, 4 scale-down; `position` is 0..1
        /// from the top-left on each axis; `intrinsic_size` is the image's own size in layout units (zero = unknown, which means fill).
        fn ui_image_fitted(
            desc: &UiElementDesc,
            texture: UiTexture,
            nearest: bool,
            fit: u8,
            position: [f32; 2],
            intrinsic_size: [f32; 2],
        ) -> bool;

        /// Loads (or returns the cached rasterization of) an SVG file at `path`, rendered at
        /// `target_px` (the SVG's largest dimension, in logical UI pixels -- re-rasterized at a new
        /// size if a previous call cached a different `target_px` for the same path). Mirrors
        /// `Engine::UiSvgCache::resolve`. Unlike texture assets, this does not go through
        /// `AssetManager`/`Asset` at all -- the cache is keyed and owned entirely inside
        /// `Engine::UiSvgCache`, so there is no asset handle to unload later; the cache simply holds
        /// the rasterized texture for the process lifetime (or until `Engine::UiSvgCache::clear`,
        /// not yet bound -- see this module's doc comment for what's out of scope).
        fn ui_load_svg(engine: Pin<&mut EngineView>, path: &str, target_px: f32) -> UiSvgOutcome;

        /// [`ui_load_svg`] for SVG text held in memory: nothing is read from or written to the filesystem. `name`
        /// identifies the icon (the same name is the same asset; the text of the first call is kept).
        fn ui_load_svg_data(engine: Pin<&mut EngineView>, name: &str, svg: &[u8], target_px: f32) -> UiSvgOutcome;

        /// Drops every cached SVG rasterization and unloads its texture (`UiSvgCache::clear_and_unload`). Call it when
        /// the raster size inputs change for good (UI scale, anti-aliasing mode) so stale sizes do not pile up; handles
        /// returned earlier are invalid, so re-run `ui_load_svg` the next time a frame draws an icon.
        fn ui_clear_svg_cache(engine: Pin<&mut EngineView>);
        /// What SVG sizes are multiplied by before rasterizing (UI scale times anti-aliasing supersampling); a change re-sizes the rasters once.
        fn ui_set_svg_raster_scale(engine: Pin<&mut EngineView>, scale: f32);

        /// Adds an SVG leaf (from [`ui_load_svg`]) as a child of the currently open element, same
        /// shape as `ui_image`. Mirrors `SFT::UI::Context::svg`. Returns `false` if there is no open
        /// frame.
        fn ui_svg(desc: &UiElementDesc, texture: UiTexture) -> bool;

        /// Whether the pointer was over the element with this id, as of the last finished frame.
        fn ui_hovered(id: &str) -> bool;
        /// Whether the element with this id was clicked this frame.
        fn ui_clicked(id: &str) -> bool;
        /// Pointer position in the current layout's coordinate space. Only meaningful inside the
        /// draw hook (zero outside of one).
        fn ui_pointer_position() -> [f32; 2];
        /// Whether the pointer is currently held down. Only meaningful inside the draw hook.
        fn ui_pointer_is_down() -> bool;

        /// Read-only snapshot of `Engine::UiPointerState`.
        fn ui_pointer_state(engine: &EngineView) -> UiPointerSnapshot;
        /// Read-only snapshot of `Engine::UiTextInputState` for this tick.
        fn ui_text_input_state(engine: &EngineView) -> UiTextInputSnapshot;

        // Mutators for `Engine::UiPointerState` / `UiTextInputState`. The engine feeds these from
        // real window events each frame; these exist to synthesize input (tests, replay, remote
        // control). Anything set here is consumed by the next UI layout like real input.
        fn ui_pointer_set_position(engine: Pin<&mut EngineView>, position: [f32; 2]);
        fn ui_pointer_set_down(engine: Pin<&mut EngineView>, down: bool);
        fn ui_pointer_cancel(engine: Pin<&mut EngineView>);
        fn ui_pointer_clear_transitions(engine: Pin<&mut EngineView>);
        fn ui_pointer_add_scroll_delta(engine: Pin<&mut EngineView>, delta: [f32; 2]);
        fn ui_pointer_clear_scroll_delta(engine: Pin<&mut EngineView>);
        fn ui_pointer_set_consumed(engine: Pin<&mut EngineView>, consumed: bool);
        /// Commits typed UTF-8 text (truncated to the engine's 31-byte event buffer).
        fn ui_text_input_apply_text(engine: Pin<&mut EngineView>, text: &str);
        /// Sets IME composition text (truncated to 511 bytes); empty text ends the composition.
        fn ui_text_input_apply_composition(engine: Pin<&mut EngineView>, text: &str, cursor: i32, selection_length: i32);
        /// `key` is a `sturdy::Key` discriminant.
        fn ui_text_input_apply_key(engine: Pin<&mut EngineView>, key: i32, pressed: bool, repeat: bool);
        fn ui_text_input_clear_transitions(engine: Pin<&mut EngineView>);

        /// Gives keyboard/text-input focus to the element with this id (it need not be open right
        /// now -- focus is looked up by id again each frame). Mirrors `SFT::UI::Context::focus`.
        /// Only meaningful inside the draw hook; a no-op if there is no open frame.
        fn ui_focus(id: &str);
        /// Byte offset into `content` of the character boundary nearest `local_x` (pixels from the
        /// text's left edge) when drawn with `style` — for placing carets and picking text.
        fn ui_hit_test_text(style: &UiTextStyle, content: &str, local_x: f32) -> usize;
        /// Natural single-line size (width, height) in layout pixels of `content` drawn with `style`.
        fn ui_measure_text(style: &UiTextStyle, content: &str) -> [f32; 2];
        /// Size of `content` wrapped to `max_width` the way the layout would wrap it (`style.wrap_mode`), known this frame.
        fn ui_measure_text_wrapped(style: &UiTextStyle, content: &str, max_width: f32) -> [f32; 2];
        /// `content` cut to fit `max_width` with an ellipsis at the end (whole characters); unchanged when it fits.
        fn ui_ellipsize(style: &UiTextStyle, content: &str, max_width: f32) -> String;
        /// The element was not laid out last frame (appearing, or back after a frame it was not drawn).
        fn ui_is_new(id: &str) -> bool;
        /// 0 unknown (not laid out last frame), 1 near, 2 far: within `margin` of the viewport and, when `container_id` is not empty, of that container.
        fn ui_proximity(id: &str, margin: f32, container_id: &str) -> u8;
        /// Keeps a scroll container pinned to its end while its content grows, until the user scrolls away from the end.
        fn ui_set_scroll_follow_end(id: &str, follow: bool);
        /// A scroll pin moved an offset since this was last asked: lay out one more frame. Clears itself.
        fn ui_take_relayout_request() -> bool;
        /// HDR displays: scales the reference white the UI is composed at (1.0 = the display's SDR white).
        fn ui_set_hdr_reference_white(scale: f32);
        /// HDR displays: the reference white in nits the UI is composed at; 0 uses the compositor's SDR white.
        fn ui_set_hdr_paper_white_nits(nits: f32);
        /// `true` lays the UI out in framebuffer pixels (pixel-art / design-size UI); `false` (default) in logical
        /// units that follow the window's content scale.
        fn ui_set_raw_pixel_layout(raw: bool);
        /// Chooses what decides where elements react to the pointer: `false` CSS-like (the default), `true` fixed to the layout.
        fn ui_set_hit_test_fixed(fixed: bool);
        /// 2 runs the draw hook twice per frame (measure, then draw), so what it asks about other elements' sizes is this frame's;
        /// 1 (the default) runs it once.
        fn ui_set_layout_passes(passes: u8);
        /// Which run of the draw hook is in progress: 0 the first, 1 the second. The pointer's edges and typed text belong to run 0.
        fn ui_layout_pass() -> u8;
        /// Shows or hides the layout engine's inspector over the UI (element tree, sizes, configs). Takes effect at the next frame.
        fn ui_set_debug_view(enabled: bool);
        /// Whether the inspector is requested: false again once the user closes it with its own close button.
        fn ui_debug_view() -> bool;
        /// Sets the debug view's colors; they apply from the next layout.
        fn ui_set_debug_view_theme(theme: &UiDebugViewTheme);
        fn ui_debug_view_theme() -> UiDebugViewTheme;
        /// Bounds (position and size, in layout pixels) of the element with this id as of the last
        /// finished layout; `found == false` if no such element was laid out.
        fn ui_element_bounds(id: &str) -> UiBounds;
        /// Whether a pointer press landed outside the element with this id this frame (click-away
        /// dismissal for popups).
        fn ui_clicked_outside(id: &str) -> bool;
        /// Whether the pointer is over any element at all.
        fn ui_pointer_over_any() -> bool;
        /// Claims the pointer for the element (drag gestures); `false` if another holds it.
        fn ui_try_capture_pointer(id: &str) -> bool;
        fn ui_has_pointer_capture(id: &str) -> bool;
        fn ui_pointer_captured() -> bool;
        fn ui_release_pointer(id: &str);
        /// Scrolls the scroll container `container_id` so `target_id` is visible; `false` if either
        /// isn't found or nothing needed to move.
        fn ui_scroll_into_view(container_id: &str, target_id: &str) -> bool;
        /// The current layout viewport in pixels.
        fn ui_viewport_size() -> [f32; 2];
        /// Whether the element with this id currently has focus. Mirrors
        /// `SFT::UI::Context::has_focus`.
        fn ui_has_focus(id: &str) -> bool;
        /// Whether *any* element currently has focus. Mirrors `SFT::UI::Context::focused`.
        fn ui_focused() -> bool;
        /// Clears focus if the element with this id currently has it (a no-op otherwise -- clearing
        /// focus while a different element holds it does nothing, matching
        /// `SFT::UI::Context::clear_focus`).
        fn ui_clear_focus(id: &str);

        /// Scroll state of the clipped (`clip_horizontal`/`clip_vertical`) element with this id, as
        /// of the last finished frame. `UiScrollMetrics::found` is `false` (every other field
        /// zeroed) if no such element was part of that frame. Mirrors
        /// `SFT::UI::Context::scroll_metrics`.
        fn ui_scroll_metrics(container_id: &str) -> UiScrollMetrics;
        /// Sets the scroll offset of the clipped element with this id, clamped to its content size
        /// same as a real scroll gesture would be. Returns `false` if no such element was part of
        /// the last finished frame (there is nothing to clamp against yet). Mirrors
        /// `SFT::UI::Context::set_scroll_offset`. Takes effect on the *next* finished frame's
        /// `ui_scroll_metrics`/rendering, same lag as a driven pointer scroll would have.
        fn ui_set_scroll_offset(container_id: &str, offset: [f32; 2]) -> bool;

        /// Draws anti-aliased polylines as one leaf element sized/positioned by `desc`
        /// (`SFT::UI::Context::stroke_paths`). All paths share the element's bounding box,
        /// scissor, and paint order — e.g. a chart's axes, gridlines, and every series in one call.
        fn ui_stroke_paths(desc: &UiElementDesc, paths: &[UiStrokePath]) -> bool;
        /// One polyline whose color is a ramp along or across it (`SFT::UI::StrokeStyle::gradient`) instead of `style.color`.
        /// Any number of stops.
        fn ui_stroke_gradient_path(desc: &UiElementDesc, path: &UiStrokePath, gradient: &UiStrokeGradient) -> bool;
        /// Draws filled (optionally rounded) rects as one leaf element
        /// (`SFT::UI::Context::fill_quads`).
        fn ui_fill_quads(desc: &UiElementDesc, quads: &[UiFillQuad]) -> bool;
        /// Draws annular sectors as one leaf element (`SFT::UI::Context::fill_sectors`).
        fn ui_fill_sectors(desc: &UiElementDesc, sectors: &[UiSector]) -> bool;
        /// Opens an element whose background is drawn by `shader` instead of the built-in rect
        /// pipeline (`SFT::UI::Context::custom_element`). Children may be added; close it with
        /// [`ui_end_element`] like any other element.
        fn ui_begin_custom_element(desc: &UiElementDesc, shader: &UiCustomShader) -> bool;
        /// Draws a polyline (flattened element-local `x, y` pairs) through `shader` instead of the
        /// built-in stroke pipeline (`SFT::UI::Context::stroke_custom`). One draw per segment; meant
        /// for a handful of stylized lines, not bulk charting.
        fn ui_stroke_custom(
            desc: &UiElementDesc,
            points: &[f32],
            half_width: f32,
            feather_px: f32,
            shader: &UiCustomShader,
        ) -> bool;
        /// Draws a line/area/bar/scatter/pie chart (axes, gridlines, ticks, legend) as one leaf
        /// element (`SFT::UI::graph`). Returns whether anything was drawn -- always `false` for an
        /// anonymous `desc` and on the first frame an id appears, since the widget sizes itself
        /// from that id's bounds in the previous finished frame.
        fn ui_graph(desc: &UiElementDesc, graph: &UiGraphDesc) -> bool;

        /// `SFT::UI::Docking::DockWorkspace`: a tabbed, splittable, drag-to-rearrange panel
        /// layout (editor-style docking). Owned by Rust through a `UniquePtr`; persists across
        /// frames and is driven once per frame from inside the UI draw hook.
        type DockWorkspace;

        /// Creates an empty workspace. `id_prefix` namespaces the element ids its chrome (tabs,
        /// dividers, close buttons) generates -- distinct per workspace.
        fn ui_dock_workspace_new(id_prefix: &str) -> UniquePtr<DockWorkspace>;
        /// Adds a panel (a tab) at `placement`. Returns `false` if `id` is already present or the
        /// placement is invalid.
        fn ui_dock_add_panel(
            workspace: Pin<&mut DockWorkspace>,
            id: &str,
            title: &str,
            closable: bool,
            placement: &UiDockPlacement,
        ) -> bool;
        fn ui_dock_remove_panel(workspace: Pin<&mut DockWorkspace>, id: &str);
        /// Moves panel `id` from `origin` into `target` (as `DockWindowCoordinator::transfer_panel`
        /// does between two windows' workspaces): looked up in `origin`, accepted by `target` at
        /// `placement`, then removed from `origin`. `false` (and nothing changes) if `origin` lacks
        /// the panel or `target` rejects it (duplicate id, invalid placement).
        fn ui_dock_transfer_panel(
            origin: Pin<&mut DockWorkspace>,
            target: Pin<&mut DockWorkspace>,
            id: &str,
            placement: &UiDockPlacement,
        ) -> bool;
        /// Title/closable of panel `id`; `false` if absent.
        fn ui_dock_panel_info(workspace: &DockWorkspace, id: &str, out: &mut UiDockPanelInfo) -> bool;
        /// The tab drag currently in progress in this workspace, if any.
        fn ui_dock_active_tab_drag(workspace: &DockWorkspace, out: &mut UiDockTabDrag) -> bool;
        /// While another workspace's tab is dragged over this one: which drop placement the
        /// pointer (workspace-local) currently targets, drawing the drop guide. Inside a UI frame.
        fn ui_dock_preview_foreign_drag_target(
            workspace: Pin<&mut DockWorkspace>,
            local_pointer: [f32; 2],
            out: &mut UiDockPlacement,
        ) -> bool;
        /// Previews (and on `released`, drops) `foreign_panel` from another workspace at the
        /// pointer. Returns whether the drop was applied. Inside a UI frame.
        fn ui_dock_preview_foreign_drag(
            workspace: Pin<&mut DockWorkspace>,
            foreign_panel: &str,
            local_pointer: [f32; 2],
            released: bool,
        ) -> bool;
        fn ui_dock_clear_foreign_drag_preview(workspace: Pin<&mut DockWorkspace>);
        fn ui_dock_has_panel(workspace: &DockWorkspace, id: &str) -> bool;
        fn ui_dock_is_empty(workspace: &DockWorkspace) -> bool;
        /// The focused leaf's `DockNodeId`, or `-1` if none.
        fn ui_dock_focused_leaf(workspace: &DockWorkspace) -> i64;
        fn ui_dock_set_content_background(workspace: Pin<&mut DockWorkspace>, color: [f32; 4]);
        /// Lays out and draws the workspace's chrome into `rect` (`x, y, width, height`, in the UI
        /// layout's coordinate space) and processes this frame's tab/divider drags. Must be
        /// called inside a UI session, before any [`ui_dock_begin_panel_content`].
        fn ui_dock_begin_frame(workspace: Pin<&mut DockWorkspace>, rect: [f32; 4], delta_seconds: f32) -> bool;
        /// Opens an element covering panel `id`'s content region (only if it's the active tab of
        /// its leaf this frame); add its content as children and close it with
        /// [`ui_end_element`]. Returns `false` (opening nothing) for a hidden or unknown panel.
        fn ui_dock_begin_panel_content(workspace: &DockWorkspace, id: &str) -> bool;
        /// Finishes the frame (drop guides, deferred drops) and drains its events.
        fn ui_dock_end_frame(workspace: Pin<&mut DockWorkspace>) -> UiDockEvents;
    }
}

use core::pin::Pin;
use std::panic::{catch_unwind, AssertUnwindSafe};

pub use ffi::EngineView;

/// Trampoline target: holds the user's boxed per-frame UI draw closure. Mirrors
/// [`sturdy_sys::LogicHandle`](crate::LogicHandle) -- the `sturdy` crate installs the closure here so
/// this crate stays free of user-facing traits.
/// See [`UiDrawHandle::draw`].
pub type UiDrawFn = Box<dyn FnMut(Pin<&mut EngineView>) + Send>;

pub struct UiDrawHandle {
    pub draw: UiDrawFn,
}

/// A UI tree's builder: called once per layout with the frame's description; returns whether another rebuild is wanted.
pub type UiTreeBuilderFn = Box<dyn FnMut(Pin<&mut EngineView>, &ffi::UiTreeFrameInfo) -> bool + Send>;

pub struct UiTreeBuilderHandle {
    pub build: UiTreeBuilderFn,
}

/// A UI tree's dirty check.
pub type UiTreeDirtyFn = Box<dyn FnMut() -> bool + Send>;

pub struct UiTreeDirtyHandle {
    pub check: UiTreeDirtyFn,
}

fn ui_invoke_tree_builder(handle: &mut UiTreeBuilderHandle, engine: Pin<&mut EngineView>, frame: &ffi::UiTreeFrameInfo) -> bool {
    guard("ui tree builder", move || (handle.build)(engine, frame))
}

fn ui_invoke_tree_dirty(handle: &mut UiTreeDirtyHandle) -> bool {
    guard("ui tree dirty check", move || (handle.check)())
}

/// A panic must never unwind into the C++ frame that invoked this callback (undefined behavior),
/// so it is reported and the process aborts instead. Duplicated per bridge module rather than
/// shared (it's a private fn in both `diagnostics.rs` and the `sturdy` crate's `runtime.rs`) since
/// each crosses the C++ boundary independently.
fn guard<R>(what: &str, f: impl FnOnce() -> R) -> R {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(value) => value,
        Err(payload) => {
            let reason = payload
                .downcast_ref::<&str>()
                .map(|s| (*s).to_owned())
                .or_else(|| payload.downcast_ref::<String>().cloned())
                .unwrap_or_else(|| "a non-string panic payload".to_owned());
            crate::diagnostics::log_error(&format!("`{what}` callback panicked: {reason}; aborting (cannot unwind through C++)"));
            std::process::abort();
        }
    }
}

fn ui_invoke_draw_hook(handle: &mut UiDrawHandle, engine: Pin<&mut EngineView>) {
    guard("ui draw hook", move || (handle.draw)(engine))
}

// SAFETY: `SFT::UI::Docking::DockWorkspace` is plain owned data (maps, vectors, strings) with no
// thread affinity or interior pointers into thread-local state; every use goes through `&mut`/`&`
// on whichever single thread runs the UI draw hook, so moving ownership across threads (the draw
// hook closure must be `Send`) is sound.
unsafe impl Send for ffi::DockWorkspace {}
