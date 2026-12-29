#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <cstddef>
#include <deque>
#include <functional>
#include <utility>
#include <memory>
#include <source_location>
#include <glm/vec2.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#pragma endregion

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/Handles.hpp>
#include <Renderer/TextInstance.hpp>
#include <Renderer/Text/Text.hpp>

#include <Renderer/UI/CustomElement.hpp>
#include <Renderer/UI/IdTable.hpp>
#include <Renderer/UI/UiEffect.hpp>
#include <Renderer/UI/Style.hpp>
#include <Renderer/UI/UiDiagnostics.hpp>
#include <Renderer/UI/TextBridge.hpp>
#include <Renderer/UI/UiFill.hpp>
#include <Renderer/UI/UiQuad.hpp>
#include <Renderer/UI/UiSector.hpp>
#include <Renderer/UI/UiStroke.hpp>

using std::deque;
using std::string;
using std::string_view;
using std::unordered_map;
using std::vector;


struct SEClay_Context;
struct SEClay_RenderCommandArray;

namespace SFT::UI {


    /// How an image element samples its texture.
    enum class ImageSampling : u8 {
        /// Bilinear (photos, scaled thumbnails).
        Linear,
        /// Nearest-neighbor: crisp pixels when scaled up (pixel art, Minecraft skins and item icons).
        Nearest,
    };

    /// How an image sits in its element's box (CSS `object-fit`). Needs the image's own size (`ImageFitOptions::intrinsic_size`).
    enum class ImageFit : u8 {
        /// Stretched to the box, whatever the aspect ratio. The default, and what every image did before this existed.
        Fill,
        /// Scaled to fit entirely inside the box, keeping its aspect ratio (letterboxed).
        Contain,
        /// Scaled to cover the box, keeping its aspect ratio; what does not fit is cropped.
        Cover,
        /// Its own size, cropped to the box.
        None,
        /// Whichever of `None` and `Contain` is smaller.
        ScaleDown,
    };

    /// `object-fit` and `object-position` for an image.
    struct ImageFitOptions {
        ImageFit fit = ImageFit::Fill;
        /// Where the image sits in the box when it does not fill it, 0..1 on each axis from the top-left (0.5, 0.5 = centered, the CSS default).
        glm::vec2 position{0.5f, 0.5f};
        /// The image's size in layout units (its texel size at 1x). Zero (unknown) means `Fill`.
        glm::vec2 intrinsic_size{0.0f};
    };

    struct ImageRef {
        Renderer::TextureHandle texture{};
        ImageSampling sampling = ImageSampling::Linear;
        ImageFitOptions fit{};
    };


    struct PointerState {
        glm::vec2 position{0.0f};
        bool down = false;
        bool pressed = false;


        /// Where the button went down. Set from the press until the release or cancel, so a drag can measure from it.
        std::optional<glm::vec2> press_position;
        bool released = false;
        bool cancelled = false;
        /// Which press of a run this is, on the frame of the press edge: 1 for a single click, 2 for a double click, 3 for a triple.
        /// 0 on every other frame. `UiInput` counts them (same spot, close in time); a source that builds a `PointerState` itself may
        /// leave it at 0, and the UI then treats every press as a single click.
        u8 click_count = 0;


        glm::vec2 scroll_delta{0.0f};

        /// The pointer is a finger or a pen (what the last button or motion came from), not a mouse. Stays after the finger lifts, until
        /// the mouse moves, so the UI can tell "no hover because no finger" from "a mouse resting here".
        bool touch = false;

        /// The same pointer with everything that happens once removed: no press, release, cancel, click count or scroll. Position and
        /// the held button stay.
        [[nodiscard]] PointerState without_edges() const noexcept {
            PointerState held = *this;
            held.pressed = false;
            held.released = false;
            held.cancelled = false;
            held.click_count = 0;
            held.scroll_delta = glm::vec2{0.0f};
            return held;
        }
    };


    struct ElementBounds {
        glm::vec2 position{0.0f};
        glm::vec2 size{0.0f};
    };

    /// An element something asked the pointer about (`hovered`, `clicked`) during a frame: where an on-screen control is, for moving a cursor
    /// between controls without a mouse (`UI::SpatialNavigator`). `key` is the element's id hash.
    struct InteractionTarget {
        u32 key = 0;
        ElementBounds box;
    };


    /// What decides where an element reacts to the pointer (`Context::hovered`, `clicked`).
    enum class HitTestMode : u8 {
        /// Like CSS: transforms move the reactive area with the drawing, `clip-path` cuts it, an element drawn above that draws something
        /// covers the ones below, and `mask-image` does not matter (a masked-out part still reacts). The default.
        Css,
        /// CSS's rules with the one thing CSS leaves out fixed: masks are reactive. Where a mask hides an element (its alpha is below 0.1), the
        /// element does not react, so what you cannot see cannot be clicked. An image mask needs the texture's pixels (a texture made from data
        /// has them; see `Context::set_mask_alpha_sampler`); without them that part stays reactive.
        Fixed,
    };

    /// One open element on `Context`'s stack: the z its children inherit and the index of its hit record (-1 for the base frame).
    struct ZFrame {
        i32 z = 0;
        i32 record = -1;
        /// The floating z (`FloatingConfig::z_index`) of the nearest floating ancestor-or-self that is attached to its parent chain: a
        /// floating child is sorted above the floating panel it belongs to, not under it just because its own z_index is 0.
        i16 float_z = 0;
        constexpr ZFrame() noexcept = default;
        constexpr ZFrame(i32 value) noexcept : z(value) {} // NOLINT: a plain z converts
        constexpr ZFrame(i32 value, i16 floating) noexcept : z(value), float_z(floating) {}
        constexpr operator i32() const noexcept { return z; } // NOLINT: used where only the z matters
    };

    class ElementScope {
      public:
        /// Disables this construction form for `ElementScope`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        ElementScope(const ElementScope &) = delete;
        /// Assigns a new value to this `ElementScope`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        ElementScope &operator=(const ElementScope &) = delete;
        /// Constructs a `ElementScope` from another instance.
        ///
        /// @param other Other object used by the operation.
        ///
        /// @note This function does not throw exceptions.
        ElementScope(ElementScope &&other) noexcept;
        /// Assigns a new value to this `ElementScope`.
        ///
        /// @param other Other object used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        ElementScope &operator=(ElementScope &&other) noexcept;
        /// Destroys the `ElementScope` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        ~ElementScope();

      private:
        friend class Context;
        /// Constructs a `ElementScope` from the supplied initialization values.
        ///
        /// @param context Context that supplies state required by the operation.
        /// @param z_stack `z_stack` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        explicit ElementScope(SEClay_Context *context, vector<ZFrame> *z_stack) noexcept;

        SEClay_Context *context_ = nullptr;


        vector<ZFrame> *z_stack_ = nullptr;
    };


    struct OutlineCacheKey {
        u64 font_id = 0;
        u32 glyph_id = 0;
        /// Compares the operands for equality.
        ///
        /// @return Returns `true` when the operands compare equal; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] friend constexpr bool operator==(const OutlineCacheKey &, const OutlineCacheKey &) = default;
    };

    struct OutlineCacheKeyHash {
        /// Invokes the callable behavior provided by `OutlineCacheKeyHash`.
        ///
        /// @param key Key used to identify the requested entry.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] usize operator()(const OutlineCacheKey &key) const noexcept;
    };


    struct QuadDraw {
        UiQuadInstance instance;
        const ImageRef *image_ref = nullptr;
        RHI::Rect2D scissor{};
        PaintKey paint{};
        /// Set only by the renderer for an effect group's composite quad: sample this view instead of the quad's image. Never set by
        /// `Context`; `view_revision` changes whenever the view does.
        RHI::TextureViewHandle view_override{};
        u64 view_revision = 0;
        /// How the quad is laid over what is under it. Only an effect group's composite sets anything but `Normal`.
        UiQuadBlend blend = UiQuadBlend::Normal;
    };


    // A resolved Context::stroke_paths()/stroke_polyline() call — unlike QuadDraw/CustomDraw, this
    // owns its `paths` outright (already offset into absolute pixel space) rather than pointing back
    // into a Context-owned deque, so FrameSnapshot doesn't need to keep a matching storage deque alive
    // alongside it the way image_storage_/custom_storage_ do.
    struct StrokeDraw {
        vector<StrokePath> paths;
        RHI::Rect2D scissor{};
        PaintKey paint{};
    };


    // A resolved Context::fill_quads() call — same ownership rationale as StrokeDraw (see its own
    // doc comment).
    struct FillQuadDraw {
        vector<FillQuad> quads;
        RHI::Rect2D scissor{};
        PaintKey paint{};
    };


    // A resolved Context::fill_sectors() call — same ownership rationale as StrokeDraw (see its own
    // doc comment).
    struct SectorDraw {
        vector<Sector> sectors;
        RHI::Rect2D scissor{};
        PaintKey paint{};
    };


    class FrameSnapshot {
      public:
        /// Constructs a `FrameSnapshot` in its default state.
        ///
        /// @note This function does not throw exceptions.
        FrameSnapshot() noexcept = default;
        /// Disables this construction form for `FrameSnapshot`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        FrameSnapshot(const FrameSnapshot &) = delete;
        /// Assigns a new value to this `FrameSnapshot`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        FrameSnapshot &operator=(const FrameSnapshot &) = delete;
        /// Constructs a `FrameSnapshot` from another instance.
        ///
        /// @note This function does not throw exceptions.
        FrameSnapshot(FrameSnapshot &&) noexcept = default;
        /// Assigns a new value to this `FrameSnapshot`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        FrameSnapshot &operator=(FrameSnapshot &&) noexcept = default;
        /// Destroys the `FrameSnapshot` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        ~FrameSnapshot() = default;


        /// Returns the current or globally available viewport extent value.
        ///
        /// @return Returns the current viewport extent value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] Core::Extent2D viewport_extent() const noexcept;


        /// Returns the current or globally available quads value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::span<const QuadDraw> quads() const noexcept;


        /// Returns the current or globally available strokes value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::span<const StrokeDraw> strokes() const noexcept;


        /// Returns the current or globally available fills value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::span<const FillQuadDraw> fills() const noexcept;


        /// Returns the current or globally available sectors value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::span<const SectorDraw> sectors() const noexcept;


        /// Returns the current or globally available custom strokes value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::span<const CustomStrokeDraw> custom_strokes() const noexcept;

        /// The effect groups (`ElementDecl::effect`) in this frame, in the order their START commands were met, so a group
        /// always comes after the group it is nested in. Draws inside a group are still in the lists above, in paint order; a
        /// group claims the ones whose `PaintKey::order` lies strictly between its `paint.order` and `last_order`.
        [[nodiscard]] std::span<const EffectGroupDraw> effect_groups() const noexcept;
        /// Every glyph the frame draws, in paint order of the text that produced them (a text shadow is a second run drawn first).
        [[nodiscard]] std::span<const Renderer::GlyphPlacement> glyphs() const noexcept { return glyphs_; }

        /// Splits `base` by effect layer (`UiEffect::layer`): element 0 is everything that is drawn in the lowest pass, then one
        /// snapshot per higher layer value that occurs, ascending. Each holds the draws and groups of the top-level elements hoisted into
        /// it, with their paint order intact. When nothing is layered the result is `{base}` itself. The pieces keep `base` alive.
        [[nodiscard]] static std::vector<std::shared_ptr<FrameSnapshot>> split_layers(std::shared_ptr<FrameSnapshot> base);

      private:
        friend class Context;
        friend class UiRenderer;

        vector<QuadDraw> quads_;
        vector<StrokeDraw> strokes_;
        vector<FillQuadDraw> fills_;
        vector<SectorDraw> sectors_;
        vector<CustomStrokeDraw> custom_strokes_;
        vector<Renderer::GlyphPlacement> glyphs_;


        vector<RHI::Rect2D> glyph_scissors_;


        vector<PaintKey> glyph_paint_;
        vector<CustomDraw> custom_draws_;
        vector<EffectGroupDraw> effect_groups_;
        /// Keeps every effect this frame points at alive for as long as the snapshot is.
        vector<std::shared_ptr<const UiEffect>> effect_storage_;
        /// The elements with properties (a glow), outermost first: the scope of draws (by paint order) each covers.
        vector<PropertyScopeDraw> property_scopes_;
        vector<std::shared_ptr<const UiProperties>> property_storage_;


        deque<ImageRef> image_storage_;
        deque<CustomShaderRef> custom_storage_;
        RHI::Rect2D full_viewport_scissor_{};
        /// Set on the pieces `split_layers` makes: the snapshot whose storage (images, custom shaders, effects) they point into.
        std::shared_ptr<const FrameSnapshot> storage_owner_;
    };


    /// The colors of the layout engine's debug view (see `Context::set_debug_view_theme`). Straight-alpha sRGB like every color here.
    /// The defaults are the view's own dark theme; an application sets these from its own palette so the inspector matches it.
    struct DebugViewTheme {
        /// The element list's background (alternating rows with `surface_alt`) and the panels.
        Color surface{0.2275, 0.2196, 0.2039, 1.0};
        Color surface_alt{0.2431, 0.2353, 0.2275, 1.0};
        /// Lines, borders and secondary text.
        Color muted{0.5529, 0.5216, 0.5294, 1.0};
        Color text{0.9333, 0.8863, 0.9059, 1.0};
        /// The row of the selected element.
        Color selected_row{0.4, 0.3137, 0.3059, 1.0};
        /// Laid over the element the pointer is on in the list. Give it some transparency.
        Color highlight{0.6588, 0.2588, 0.1098, 0.3922};
        Color close{0.851, 0.3569, 0.2627, 1.0};
        /// Notes about an element (offscreen, duplicate id).
        Color warning{0.9529, 0.5255, 0.1882, 1.0};
        /// The tags naming what an element has: a border, a floating placement, scrolling, an aspect ratio, an image, text, a custom
        /// element, shared settings (color, radius, ...).
        Color tag_border{0.4235, 0.3569, 0.4824, 1.0};
        Color tag_floating{0.9804, 0.4118, 0.0, 1.0};
        Color tag_scroll{0.949, 0.7686, 0.3529, 1.0};
        Color tag_aspect{0.3961, 0.5843, 0.7608, 1.0};
        Color tag_image{0.4745, 0.7412, 0.6039, 1.0};
        Color tag_text{0.4118, 0.8235, 0.9059, 1.0};
        Color tag_custom{0.0431, 0.2824, 0.4196, 1.0};
        Color tag_shared{0.9529, 0.5255, 0.1882, 1.0};
    };

    class Context {
      public:
        /// Constructs a `Context` in its default state.
        ///
        /// @note This function does not throw exceptions.
        Context() noexcept = default;
        /// Disables this construction form for `Context`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        Context(const Context &) = delete;
        /// Assigns a new value to this `Context`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        Context &operator=(const Context &) = delete;
        /// Constructs a `Context` from another instance.
        ///
        /// @param other Other object used by the operation.
        ///
        /// @note This function does not throw exceptions.
        Context(Context &&other) noexcept;
        /// Assigns a new value to this `Context`.
        ///
        /// @param other Other object used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        Context &operator=(Context &&other) noexcept;
        /// Destroys the `Context` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        ~Context();

        struct Config {
            /// Non-zero selects a fixed-size context with exactly this many bytes, which can never grow (and truncates a layout that does not
            /// fit it). Zero (the default) selects a growable context: it sizes itself to the layout, between frames, up to `memory_limit_bytes`.
            usize arena_capacity_bytes = 0;
            /// Starting element budget. A growable context grows past it (and, with `allow_shrink`, returns to it) as the UI needs; a
            /// fixed context keeps it as a hard limit.
            u32 max_element_count = 2048;
            /// Most memory a growable context may hold at once. 0 selects 1 GiB. Past it the layout is truncated (and reported) rather than
            /// growing further.
            usize memory_limit_bytes = 0;
            /// Give memory back after the layout has needed far less than it holds for about half a minute.
            bool allow_shrink = true;
            /// When text asks for font id 0 and nothing was registered under it, load the embedded
            /// default font instead of silently drawing nothing. Turn off for layouts that must not
            /// depend on glyph metrics (e.g. tests with hard-coded pointer positions).
            bool load_default_font = true;
        };


        /// Creates a `Context` resource or value from the supplied parameters.
        ///
        /// @param config Configuration values controlling the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] static Core::RendererExpected<Context> create(const Config &config);

        // ---- debug view -----------------------------------------------------------------------------------------------------------------
        //
        // An inspector the layout engine can draw over the UI (the element tree, sizes, configs, warnings). Whether it exists at all, and
        // how a user reaches it (a key, a menu item, a command line flag, an environment variable, never), is the application's decision:
        // the engine never turns it on by itself and binds no key. Safe to switch at any time, including mid-session; the view appears from
        // the next `begin_layout`, narrowing the layout area by the panel width.

        void set_debug_view_enabled(bool enabled) noexcept;
        [[nodiscard]] bool debug_view_enabled() const noexcept;
        /// Width in layout units of the strip the view takes from the right of the layout while it is on (the layout area, `viewport_size()`
        /// less this, is what is left for the application's own UI).
        [[nodiscard]] static u32 debug_view_width() noexcept;
        /// Sets the debug view's colors for every context in the process; they apply from the next layout. Call it from the thread that
        /// builds the UI, between layouts.
        static void set_debug_view_theme(const DebugViewTheme &theme) noexcept;
        [[nodiscard]] static DebugViewTheme debug_view_theme() noexcept;

        // ---- diagnostics ----------------------------------------------------------------------------------------------------------------

        /// Everything that went wrong in this context, as data. See `UiDiagnostics`.
        [[nodiscard]] UiDiagnostics &diagnostics() noexcept { return diagnostics_->store; }
        [[nodiscard]] const UiDiagnostics &diagnostics() const noexcept { return diagnostics_->store; }

        /// How much memory the layout engine holds and how much the last frame used of each buffer.
        struct MemoryStats {
            bool growable = false;
            /// The last finished frame left something out for lack of room (see the diagnostics for what and how much).
            bool truncated_last_frame = false;
            usize bytes_reserved = 0;
            usize bytes_limit = 0;
            u32 element_budget = 0;
            u32 grow_count = 0;
            u32 shrink_count = 0;
            /// What the last frame asked for against what each buffer holds. "Asked for" counts what was rejected too.
            u32 elements_used = 0, elements_capacity = 0;
            u32 configs_used = 0, configs_capacity = 0;
            u32 text_lines_used = 0, text_lines_capacity = 0;
            u32 draw_commands_used = 0, draw_commands_capacity = 0;
        };
        [[nodiscard]] MemoryStats memory_stats() const noexcept;


        /// Registers font using the supplied arguments and current state.
        ///
        /// @param font_id Identifier of the target object or resource.
        /// @param font `font` value used by the operation.
        /// @param emoji_fallback Fallback value used when the primary value is unavailable.
        /// @param fallbacks Fallback value used when the primary value is unavailable.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void register_font(FontId font_id, const Text::Font &font, const Text::Font *emoji_fallback = nullptr,
                           std::span<const Text::Font *const> fallbacks = {}, bool emoji_is_color = true);

        /// Registers a stack built by `Text::FontManager` (a role or family, with its emoji font and script fallbacks) under `font_id`; the
        /// context keeps the stack alive. This is how an application points UI font ids at "the serif font", "the monospace font", and so on.
        void register_font_stack(FontId font_id, std::shared_ptr<const Text::ResolvedFontStack> stack);

        /// Forgets `font_id`. Registering a different font under an id that is in use is also fine at any time: the
        /// text caches start over for that id, so a live font change re-shapes on the next frame.
        void unregister_font(FontId font_id);

        /// OpenType features for all text in `font_id` (`kern,liga,-calt,onum`); see `TextBridge::set_font_features`.
        void set_font_features(FontId font_id, string_view comma_separated_features);

        /// Forces SDF or MSDF glyph rasterization for all non-color UI text, or lets the size decide (`Auto`). Takes
        /// effect from the next frame; the formats have separate atlases so nothing is invalidated.
        void set_text_raster_preference(Text::RasterPreference preference) noexcept { text_raster_preference_ = preference; }
        [[nodiscard]] Text::RasterPreference text_raster_preference() const noexcept { return text_raster_preference_; }


        /// Starts a layout frame.
        ///
        /// @param viewport_size Target size in framebuffer pixels. Layout runs in
        ///        `viewport_size / pixel_scale()` logical units.
        /// @param pointer Pointer state in framebuffer pixels; converted to logical units here.
        /// @param delta_seconds `delta_seconds` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void begin_layout(glm::vec2 viewport_size, const PointerState &pointer = {}, f32 delta_seconds = 0.0f,
                          std::source_location site = std::source_location::current());


        /// Returns the current layout viewport in logical UI pixels.
        ///
        /// Widgets use this to constrain floating content such as menus to the visible context.
        [[nodiscard]] glm::vec2 viewport_size() const noexcept { return layout_size_; }


        /// Sets how many framebuffer pixels one logical layout unit covers (the display's content
        /// scale for on-screen UI; 1 for raw-pixel UI). Widget sizes, font sizes, element bounds and
        /// `pointer_position()` are all in logical units; `finish_frame()` emits pixel geometry and
        /// rasterizes text at the scaled size so it stays sharp. Takes effect at the next `begin_layout()`.
        ///
        /// @param scale Pixels per logical unit; non-finite or non-positive values are treated as 1.
        ///
        /// @note This function does not throw exceptions.
        void set_pixel_scale(f32 scale) noexcept;
        /// Turns snapping of box edges to whole framebuffer pixels on (the default) or off. With it on, rectangles, borders and images are
        /// rounded to the pixel grid when the frame is resolved (see `snap_quad_to_pixels`), so a fractional layout position or size does not
        /// leave one side of a slider, switch, radio dot or border half covered. Turn it off to keep exact sub-pixel motion. Takes effect
        /// at the next `finish_frame()`.
        void set_pixel_snapping(bool enabled) noexcept { pixel_snap_ = enabled; }
        [[nodiscard]] bool pixel_snapping() const noexcept { return pixel_snap_; }
        /// Chooses what decides where elements react to the pointer: `HitTestMode::Css` (the default) follows transforms and clip-paths and lets a
        /// drawn element cover the ones below; `Fixed` keeps every element's reactive area at its laid-out box. Takes effect immediately.
        void set_hit_test_mode(HitTestMode mode) noexcept { hit_test_mode_ = mode; }
        [[nodiscard]] HitTestMode hit_test_mode() const noexcept { return hit_test_mode_; }
        /// How `HitTestMode::Fixed` reads an image mask: the mask value (alpha, or luminance times alpha when the flag is set) of `texture` at
        /// `uv` (0..1 across the image), or nothing when the pixels are not known. `UiSurface` installs one from its renderer.
        using MaskAlphaSampler = std::function<std::optional<f32>(Renderer::TextureHandle texture, glm::vec2 uv, bool luminance)>;
        void set_mask_alpha_sampler(MaskAlphaSampler sampler) { mask_alpha_sampler_ = std::move(sampler); }

        /// Returns the pixel scale set with `set_pixel_scale()`.
        ///
        /// @return Framebuffer pixels per logical unit.
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 pixel_scale() const noexcept { return pixel_scale_; }


        /// Sets the scroll settings for this `Context`.
        ///
        /// @param settings Configuration values controlling the operation.
        ///
        /// @note This function does not throw exceptions.
        void set_scroll_settings(const ScrollSettings &settings) noexcept;
        /// Scrolls settings using the supplied arguments and current state.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const ScrollSettings &scroll_settings() const noexcept;


        /// Sets the cursor management enabled for this `Context`.
        ///
        /// @param enabled Whether the associated behavior is enabled.
        ///
        /// @note This function does not throw exceptions.
        void set_cursor_management_enabled(bool enabled) noexcept;
        /// Returns the current or globally available cursor management enabled value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool cursor_management_enabled() const noexcept;


        /// Returns the current or globally available desired cursor value.
        ///
        /// @return Returns the current desired cursor value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] CursorIcon desired_cursor() const noexcept;


        /// Performs the force cursor operation for `Context` using the supplied arguments.
        ///
        /// @param icon `icon` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void force_cursor(CursorIcon icon) noexcept;

        /// Performs the element operation for `Context` using the supplied arguments.
        ///
        /// @param decl `decl` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ElementScope element(const ElementDecl &decl, std::source_location site = std::source_location::current());
        /// Performs the text operation for `Context` using the supplied arguments.
        ///
        /// @param content `content` value used by the operation.
        /// @param style `style` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void text(const ustr &content, const TextStyle &style, std::source_location site = std::source_location::current());
        /// Performs the image operation for `Context` using the supplied arguments.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param texture Texture used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void image(const ElementDecl &decl, Renderer::TextureHandle texture, ImageSampling sampling = ImageSampling::Linear,
                   std::source_location site = std::source_location::current());
        /// Like `image`, with `object-fit` / `object-position`: the image is scaled and placed in the element's box as `fit` says, and
        /// cropped to it where it overflows.
        void image(const ElementDecl &decl, Renderer::TextureHandle texture, const ImageFitOptions &fit,
                   ImageSampling sampling = ImageSampling::Linear, std::source_location site = std::source_location::current());


        /// Computes the hit test text byte offset required by the supplied values.
        ///
        /// @param style `style` value used by the operation.
        /// @param utf8_content `utf8_content` value used by the operation.
        /// @param local_x `local_x` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] usize hit_test_text_byte_offset(const TextStyle &style, string_view utf8_content, f32 local_x);

        /// Width and height in logical pixels of `utf8_content` laid out on one line with `style`, before any wrapping
        /// (the shaped line's natural size). Zero for empty text or an unregistered font. Usable before layout, for
        /// truncation and sizing decisions.
        [[nodiscard]] glm::vec2 measure_text(const TextStyle &style, string_view utf8_content);

        /// Distance in pixels from the top of a line of text drawn with `style` to its baseline (the primary font's ascender at
        /// the style's size). Zero when the font is not registered.
        [[nodiscard]] f32 text_ascent(const TextStyle &style);


        /// Performs the svg operation for `Context` using the supplied arguments.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param texture Texture used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void svg(const ElementDecl &decl, Renderer::TextureHandle texture);


        /// Performs the custom element operation for `Context` using the supplied arguments.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param shader Shader used or affected by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] ElementScope custom_element(const ElementDecl &decl, const CustomShaderRef &shader,
                                                 std::source_location site = std::source_location::current());


        /// Draws one or more anti-aliased polylines (see Shaders/ui_stroke.slang) as a single leaf
        /// element sized/positioned by `decl`, same as image()/svg(). Each path's `points` are in the
        /// element's own local space (relative to its own top-left, e.g. [0, width] x [0, height] for
        /// a chart's plot area) — resolved to absolute pixel space once the element's own layout is
        /// known, at Context::finish_frame() time. All paths share one bounding box/scissor/paint
        /// order, which is what lets a chart widget draw axis lines, gridlines, and every data series
        /// inside the same plot rect from a single call — see StrokePolylineData's own doc comment
        /// (UI/UiStroke.hpp) for why that's a single call instead of one leaf element per line.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param paths Paths used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void stroke_paths(const ElementDecl &decl, std::span<const StrokePath> paths);

        /// Convenience wrapper around stroke_paths() for a single polyline.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param points Points used or affected by the operation.
        /// @param style `style` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void stroke_polyline(const ElementDecl &decl, std::span<const glm::vec2> points, const StrokeStyle &style);


        /// Draws one or more filled (optionally rounded) rects as a single leaf element sized/
        /// positioned by `decl`, same as stroke_paths() but for solid fills instead of lines — reuses
        /// UiQuadPipeline directly rather than a new pipeline (see UiRenderer.cpp's
        /// PaintEntry::Kind::Fill handling). Each quad's `position`/`size` are in the element's own
        /// local space, resolved to absolute pixel space at Context::finish_frame() time. See
        /// FillQuadListData's own doc comment (UI/UiFill.hpp) for why multiple quads share one call.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param quads Quads used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void fill_quads(const ElementDecl &decl, std::span<const FillQuad> quads);


        /// Draws one or more annular sectors ("pie slices") as a single leaf element sized/positioned
        /// by `decl`, same as fill_quads()/stroke_paths() but via UiSectorPipeline instead. Each
        /// sector's `center` is in the element's own local space, resolved to absolute pixel space at
        /// Context::finish_frame() time. See SectorListData's own doc comment (UI/UiSector.hpp) for
        /// why multiple sectors share one call.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param sectors Sectors used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void fill_sectors(const ElementDecl &decl, std::span<const Sector> sectors);


        /// Draws a polyline through a caller-supplied fragment shader instead of ui_stroke.slang, as
        /// a single leaf element sized/positioned by `decl` — the stroke-shaped sibling of
        /// custom_element(). See CustomStrokeElementData's own doc comment (UI/CustomElement.hpp) for
        /// the unbatched-per-segment cost model and `shader`'s vertexMain contract.
        ///
        /// @param decl `decl` value used by the operation.
        /// @param points Points used or affected by the operation.
        /// @param half_width Requested or available size for the operation.
        /// @param feather_px Requested or available size for the operation.
        /// @param shader Shader used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void stroke_custom(const ElementDecl &decl, std::span<const glm::vec2> points, f32 half_width,
                           f32 feather_px, const CustomShaderRef &shader);


        /// Performs the hovered operation for `Context` using the supplied arguments.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool hovered(const UString &id) const noexcept;


        /// Performs the clicked operation for `Context` using the supplied arguments.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool clicked(const UString &id) const noexcept;


        /// Performs the pointer down operation for `Context` using the supplied arguments.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_down(const UString &id) const noexcept;

        /// Returns the current or globally available pointer position value.
        ///
        /// @return Returns the current pointer position value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] glm::vec2 pointer_position() const noexcept;
        /// Reports whether pointer is down.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_is_down() const noexcept;
        /// Returns the current or globally available pointer pressed this frame value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_pressed_this_frame() const noexcept;
        /// Returns the current or globally available pointer released this frame value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_released_this_frame() const noexcept;
        /// Returns the current or globally available pointer cancelled this frame value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_cancelled_this_frame() const noexcept;


        /// Performs the element bounds operation for `Context` using the supplied arguments.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note Normal inability to produce a value is represented by an empty optional.
        /// @note This function does not throw exceptions.
        [[nodiscard]] std::optional<ElementBounds> element_bounds(const UString &id) const noexcept;

        /// Turns on recording of every element the frame asked the pointer about, with its box. Off by default (it costs a table insert per
        /// query); `UI::SpatialNavigator` and controller navigation turn it on.
        void set_collect_interaction_targets(bool enabled) noexcept { nav_targets_.collect = enabled; }
        /// The elements the last finished frame asked the pointer about (empty unless collection is on).
        [[nodiscard]] std::span<const InteractionTarget> interaction_targets() const noexcept { return nav_targets_.last; }


        /// Attempts to capture pointer without requiring normal failure to be exceptional.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns `true` when the operation succeeds; otherwise returns `false`.
        /// @note Normal failure is reported by returning `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool try_capture_pointer(const UString &id) noexcept;
        /// Reports whether this `Context` has pointer capture.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool has_pointer_capture(const UString &id) const noexcept;
        /// Returns the current or globally available pointer captured value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_captured() const noexcept;
        /// Releases pointer using the supplied arguments and current state.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void release_pointer(const UString &id) noexcept;


        /// Performs the focus operation for `Context` using the supplied arguments.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void focus(const UString &id);
        /// Reports whether this `Context` has focus.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool has_focus(const UString &id) const noexcept;
        /// Returns the current or globally available focused value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool focused() const noexcept;
        /// Clears focus.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void clear_focus(const UString &id) noexcept;


        /// Returns the current or globally available pointer over any value.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool pointer_over_any() const noexcept;


        /// Performs the clicked outside operation for `Context` using the supplied arguments.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool clicked_outside(const UString &id) const noexcept;

        /// How many presses are in the run the last press edge belonged to (1 single, 2 double, ...). Only meaningful on the frame
        /// `pointer_pressed_this_frame()` is true. 1 when the pointer source does not count (`PointerState::click_count` is 0).
        [[nodiscard]] u8 click_count() const noexcept { return click_count_; }
        /// The press that began this frame landed on `id` and is the second (or later) press of a run: a double click.
        [[nodiscard]] bool double_clicked(const UString &id) const noexcept { return click_count_ >= 2 && clicked(id); }

        // ---- drag and drop ----------------------------------------------------------------------------------------------------------
        //
        // A drag source arms when the press lands on it and becomes a drag once the pointer has moved `drag_threshold()` away with the
        // button held. The drag ends on release (`DragInfo::dropped`, the frame a drop target acts on it) or on cancel (nothing drops).
        // The application draws the ghost and any drop marker itself, at `drag().position` and from `drop_target(id)`; give the ghost
        // `capture_pointer = false` so it does not take the pointer from the target under it.

        struct DragInfo {
            /// A drag is in progress, or ended this frame.
            bool active = false;
            /// The button was released this frame: this frame, and only this one, is when a drop target acts.
            bool dropped = false;
            /// What the source handed to `drag_source`: an index, a handle, an entity id.
            u64 payload = 0;
            /// The press position, the pointer, and the way from one to the other.
            glm::vec2 start{0.0f};
            glm::vec2 position{0.0f};
            glm::vec2 delta{0.0f};
        };
        struct DropInfo {
            /// A drag is in progress and the pointer is over this target.
            bool over = false;
            /// The drag was released over this target this frame.
            bool dropped = false;
            u64 payload = 0;
            /// The pointer in the target's own space, and as a 0..1 fraction of its size: `fraction.y < 0.5` is "before", for a list.
            glm::vec2 local{0.0f};
            glm::vec2 fraction{0.0f};
        };
        /// Declares `id` (an element drawn this frame) as something that can be dragged, carrying `payload`. Call it every frame the
        /// source is visible, after drawing it.
        void drag_source(const UString &id, u64 payload = 0) noexcept;
        /// `id` is the source of the drag in progress, past the threshold.
        [[nodiscard]] bool dragging(const UString &id) const noexcept;
        [[nodiscard]] DragInfo drag() const noexcept;
        /// What a drag means for the element `id`. Call it after drawing the target.
        [[nodiscard]] DropInfo drop_target(const UString &id) const noexcept;
        /// How far, in layout units, the pointer travels with the button held before a press on a source becomes a drag. Default 4.
        void set_drag_threshold(f32 distance) noexcept { drag_threshold_ = distance; }
        [[nodiscard]] f32 drag_threshold() const noexcept { return drag_threshold_; }

        // ---- lifecycle and measuring ------------------------------------------------------------------------------------------------

        /// The element `id` was not laid out last frame: it is appearing (a popup opening, a row added), or coming back after a frame it was
        /// not drawn. Ask while declaring it; use it to restart an animation or to skip the outside click that opened it. An element
        /// declared again with the same id the next frame is no longer new.
        [[nodiscard]] bool is_new(const UString &id) const noexcept;
        /// Where an element is relative to what can be seen, for lazy work (decoding an image only once its tile is about to scroll in).
        enum class Proximity : u8 {
            /// The element was not laid out last frame, so there is nothing to judge by (ask again next frame, or use `layout_twice`).
            Unknown,
            /// Within `margin` of the viewport, and of the container when one was given.
            Near,
            /// Farther than that.
            Far,
        };
        /// How close `id` is to being seen: within `margin` layout units of the viewport and, when `container_id` names a scroll container
        /// (or any clipping element), of that container's own bounds, from last frame's layout. A gallery tile asks this with its list's id
        /// and a margin of a screen's worth, and starts loading only the tiles that are `Near`.
        [[nodiscard]] Proximity proximity(const UString &id, f32 margin = 0.0f, const UString &container_id = {}) const noexcept;

        /// The size `utf8_content` takes when wrapped to `max_width` the way the layout would wrap it (`style.wrap_mode`; `Anywhere` also
        /// breaks long words), available this very frame: no layout pass needed. Sizing a tooltip or a fitted label starts here.
        [[nodiscard]] glm::vec2 measure_text_wrapped(const TextStyle &style, string_view utf8_content, f32 max_width);
        /// `utf8_content` cut to fit `max_width` with an ellipsis at the end when it does not (whole characters; unchanged when it fits).
        [[nodiscard]] string ellipsize(const TextStyle &style, string_view utf8_content, f32 max_width);

        /// Keeps the scroll container `id` pinned to its end while its content grows (a chat log, a console), until the user scrolls
        /// away from the end; scrolling back to the end re-attaches it. Replaces counting frames and retrying a jump to the bottom.
        /// The pin lands in the layout after the one that grew: `take_relayout_request` says when to draw one more frame.
        void set_scroll_follow_end(const UString &id, bool follow);
        /// A pin moved a scroll offset since this was last asked: the host should lay out one more frame. Clears itself.
        [[nodiscard]] bool take_relayout_request() noexcept { return std::exchange(relayout_requested_, false); }

        // ---- tweens -----------------------------------------------------------------------------------------------------------------
        //
        // A value that eases toward a target instead of jumping to it: hover fades, expanding panels, sliding indicators. State is kept
        // per `id` by the context and advances by the frame's `delta_seconds`, so the application keeps no timers. A tween that is not
        // asked for during a frame is dropped, and the next ask starts from its target (no stale animation resumes).

        /// The value of tween `id` this frame, easing toward `target` over `duration` seconds with `easing` (`Easing::cubic_out` when null).
        /// The first call returns `target` itself: nothing animates in from nowhere. Changing `target` restarts from the current value.
        [[nodiscard]] f32 tween(const UString &id, f32 target, f32 duration, EasingFn easing = nullptr) noexcept;
        /// Four lanes at once, for colors and rectangles; they share one clock.
        [[nodiscard]] glm::vec4 tween(const UString &id, glm::vec4 target, f32 duration, EasingFn easing = nullptr) noexcept;
        /// Whether tween `id` has not reached its target yet (the frame still needs to be redrawn to see it move).
        [[nodiscard]] bool tween_active(const UString &id) const noexcept;
        /// Any tween is still moving: the application can keep requesting frames while this holds and stop when it does not.
        [[nodiscard]] bool any_tween_active() const noexcept { return active_tweens_ != 0; }

        /// Scrolls into view using the supplied arguments and current state.
        ///
        /// @param container_id Identifier of the target object or resource.
        /// @param target_id Identifier of the target object or resource.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        bool scroll_into_view(const UString &container_id, const UString &target_id) noexcept;


        struct ScrollMetrics {
            bool found = false;


            glm::vec2 offset{0.0f};
            glm::vec2 content_size{0.0f};
            glm::vec2 container_size{0.0f};
            bool horizontal = false;
            bool vertical = false;
        };
        /// Scrolls metrics using the supplied arguments and current state.
        ///
        /// @param container_id Identifier of the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] ScrollMetrics scroll_metrics(const UString &container_id) const noexcept;


        /// Computes the set scroll offset required by the supplied values.
        ///
        /// @param container_id Identifier of the target object or resource.
        /// @param offset Offset from the beginning of the relevant range or buffer.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        bool set_scroll_offset(const UString &container_id, glm::vec2 offset) noexcept;


        /// Returns the current or globally available finish frame value.
        ///
        /// @return Returns the current finish frame value.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] FrameSnapshot finish_frame(std::source_location site = std::source_location::current());
        /// Ends the layout like `finish_frame` (bounds, scroll offsets, tweens, focus are recorded) but builds no draw data. The first
        /// half of a two-pass frame: see `layout_twice`.
        void discard_frame(std::source_location site = std::source_location::current());

        /// Builds a frame in two layout passes so that what a widget asks about *other* elements' sizes (`element_bounds`,
        /// `place_popover`, `is_new`, a fitted label, a flip direction, a focus ring) is this frame's, not last frame's. `build` declares the
        /// whole UI; it runs twice: once to measure, then again against that layout. The pointer's one-frame edges (press, release,
        /// scroll) belong to the first run only, and time advances once, so a click handled in the first run is not handled twice.
        /// Anything else `build` does that is not idempotent (appending to a list, consuming typed text) is the caller's to guard: take
        /// input in the first run (`pass == 0`) and leave it alone in the second.
        ///
        /// Costs one extra layout and declaration run per frame; leave single pass for UIs that do not need it.
        template <class Build>
        [[nodiscard]] FrameSnapshot layout_twice(glm::vec2 viewport_size, const PointerState &pointer, f32 delta_seconds, Build &&build,
                                                 std::source_location site = std::source_location::current()) {
            begin_layout(viewport_size, pointer, delta_seconds, site);
            build(0);
            discard_frame(site);
            begin_layout(viewport_size, pointer.without_edges(), 0.0f, site);
            build(1);
            return finish_frame(site);
        }


        /// Performs the finish frame operation for `Context` using the supplied arguments.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] FrameSnapshot finish_frame(glm::vec2);

        /// Destroys or releases the `Context` resource represented by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy() noexcept;

      private:
        /// Sets the current for this `Context`.
        ///
        /// @note This function does not throw exceptions.
        void set_current() const noexcept;
        [[nodiscard]] FrameSnapshot finish_frame_impl(std::source_location site, bool build_snapshot);

        // The phases of finish_frame_impl, in the order they run.
        void report_layout_capacity();
        void record_laid_out_bounds();
        void pin_followed_containers();
        void record_scroll_offsets();
        void rotate_navigation_targets();
        void retire_stale_tweens();
        void record_hit_shapes();
        void drop_vanished_focus_and_capture();
        void hand_storage_to_snapshot(FrameSnapshot &snapshot);

        // Turning render commands into snapshot content: `emit_commands` walks them, `emit_command` dispatches one to the handler for its kind.
        struct CommandWalk;
        void emit_commands(SEClay_RenderCommandArray &commands, FrameSnapshot &snapshot);
        void emit_command(CommandWalk &walk);
        void emit_rectangle(CommandWalk &walk);
        void emit_border(CommandWalk &walk);
        void emit_image(CommandWalk &walk);
        void emit_text(CommandWalk &walk);
        void emit_custom(CommandWalk &walk);
        void push_scissor(CommandWalk &walk);
        void pop_scissor(CommandWalk &walk);
        void open_effect_group(CommandWalk &walk);
        void close_effect_group(CommandWalk &walk);
        void open_property_scope(CommandWalk &walk);
        void close_property_scope(CommandWalk &walk);

        /// Updates desired cursor from the supplied values.
        ///
        /// @param decl `decl` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void update_desired_cursor(const ElementDecl &decl) noexcept;

        /// Converts a resolved snapshot's logical-unit geometry to framebuffer pixels.
        ///
        /// @param snapshot Snapshot to convert in place.
        ///
        /// @note This function does not throw exceptions.
        void scale_snapshot_to_pixels(FrameSnapshot &snapshot) const noexcept;

        SEClay_Context *context_ = nullptr;
        /// Backing memory of a fixed-size context (`Config::arena_capacity_bytes != 0`); empty for a growable one, which owns its own.
        vector<std::byte> arena_memory_;
        /// Heap-allocated so the error handler registered with the layout engine keeps a stable pointer across moves of this context
        /// (`owner` is re-pointed by the move operations).
        struct DiagnosticsHub {
            UiDiagnostics store;
            Context *owner = nullptr;
        };
        std::unique_ptr<DiagnosticsHub> diagnostics_ = std::make_unique<DiagnosticsHub>();
        /// The most recent UI API call (static strings from `std::source_location`), attached to any error raised while it runs.
        struct ApiSite {
            const char *file = nullptr;
            const char *function = nullptr;
            u32 line = 0;
            u32 column = 0;
        } api_site_;

        void note_call_site(const std::source_location &site) noexcept {
            api_site_ = ApiSite{site.file_name(), site.function_name(), site.line(), site.column()};
        }

      public:
        /// A problem found by the layout engine, in the engine's own terms (no layout-engine types leak into this header). Internal: the
        /// registered error handler fills this in and hands it to `report_layout_error`.
        struct LayoutErrorInfo {
            u32 type = 0;
            u32 detail = 0;
            i64 value = 0;
            i64 limit = 0;
            const char *message = nullptr;
            usize message_length = 0;
            const char *source_file = nullptr;
            const char *source_function = nullptr;
            i32 source_line = 0;
            u32 frame = 0;
        };
        /// Turns a layout-engine problem into a `UiErrorReport` (path, call sites, native stack) and records it. Never throws.
        void report_layout_error(const LayoutErrorInfo &info) noexcept;
        /// Entry point for the registered handler: `hub` is the opaque pointer given to the layout engine when the context was created.
        static void dispatch_layout_error(void *hub, const LayoutErrorInfo &info) noexcept;

      private:
        TextBridge text_bridge_;


        deque<string> text_storage_;
        deque<ImageRef> image_storage_;
        deque<CustomShaderRef> custom_storage_;
        deque<StrokePolylineData> stroke_storage_;
        deque<FillQuadListData> fill_storage_;
        deque<SectorListData> sector_storage_;
        deque<CustomStrokeElementData> custom_stroke_storage_;
        /// Effects declared this frame: SEClay holds raw pointers to them until the layout ends, and the snapshot then takes over.
        vector<std::shared_ptr<const UiEffect>> effect_storage_;
        /// Properties declared this frame, kept alive the same way.
        vector<std::shared_ptr<const UiProperties>> property_storage_;


        unordered_map<OutlineCacheKey, Text::GlyphOutline, OutlineCacheKeyHash> outline_cache_;
        /// Framebuffer-pixel extent of the current frame.
        Core::Extent2D layout_extent_{1, 1};
        /// Logical-unit size Clay lays out in: `layout_extent_ / pixel_scale_`.
        glm::vec2 layout_size_{1.0f};
        f32 pixel_scale_ = 1.0f;
        bool pixel_snap_ = true;
        Text::RasterPreference text_raster_preference_ = Text::RasterPreference::Auto;


        glm::vec2 pointer_position_{0.0f};
        glm::vec2 pointer_press_position_{0.0f};
        bool pointer_down_ = false;
        /// What the input said about the button, before a finger that might turn into a scroll was held back from the widgets.
        bool raw_pointer_down_ = false;
        /// A finger's life: not down, down but undecided (held back from widgets), scrolling a list, or delivered to widgets as a press.
        enum class TouchPhase : u8 { Idle, Pending, Scrolling, Delivered };
        TouchPhase touch_phase_ = TouchPhase::Idle;
        f32 touch_hold_seconds_ = 0.0f;
        glm::vec2 touch_origin_{0.0f};
        /// A tap was delivered as a press; its release goes out next frame so widgets see both edges.
        bool touch_release_next_ = false;
        bool pointer_pressed_this_frame_ = false;
        bool pointer_released_this_frame_ = false;
        bool pointer_cancelled_this_frame_ = false;
        string pointer_capture_id_;
        string focused_id_;


        /// The ids declared this frame: a flat array of hash keys with their names packed in one buffer (the names only feed diagnostics),
        /// instead of one heap string per element per frame. Both keep their capacity from frame to frame.
        struct FrameIds {
            struct Entry {
                u32 key = 0;
                u32 name_offset = 0;
                u32 name_length = 0;
            };
            vector<Entry> entries;
            string names;
            void add(u32 key, string_view name) {
                entries.push_back(Entry{key, static_cast<u32>(names.size()), static_cast<u32>(name.size())});
                names.append(name);
            }
            [[nodiscard]] string_view name_of(const Entry &entry) const noexcept {
                return string_view{names}.substr(entry.name_offset, entry.name_length);
            }
            [[nodiscard]] usize size() const noexcept { return entries.size(); }
            void clear() noexcept {
                entries.clear();
                names.clear();
            }
        };
        FrameIds current_frame_ids_;
        /// Per-edge border descriptions of this frame's elements, by SEClay element id (a Border command is matched to its element here).
        vector<std::shared_ptr<const BorderEdges>> border_edges_storage_;
        /// Decoration and shadow of the text elements declared this frame; a text command finds its entry through the high bits of its user data.
        struct TextExtras {
            TextDecoration decoration;
            TextShadow shadow;
            bool synthetic_bold = false;
            bool synthetic_italic = false;
        };
        vector<TextExtras> text_extras_;
        /// Hit testing through transforms and clip shapes. Every element declared this frame is recorded (its place in the tree, its z, whether it
        /// draws anything); when a frame has a transform or a clip-path, the records are laid out at the end of it and `hovered` / `clicked` use
        /// them for the elements under such an ancestor: the pointer is mapped through each transform and tested against each clip shape on the
        /// way down, and an element drawn above that also holds the pointer covers it.
        struct HitRecord {
            u32 clay_id = 0;
            i32 parent = -1;
            i32 z = 0;
            /// Draws something (a background, border, image or effect): only such an element can cover another.
            bool solid = false;
            const UiEffect *effect = nullptr; // valid only until the frame is finished
        };
        struct HitLaidOut {
            ElementBounds box;
            i32 parent = -1;
            i32 z = 0;
            bool solid = false;
            std::optional<UiTransform2D> transform;
            std::optional<UiClipShape> clip;
            std::optional<UiMaskShape> mask;
            bool shaped_ancestry = false; // this element or an ancestor has a transform or a clip shape
        };
        vector<HitRecord> hit_records_;
        IdTable<i32> hit_record_by_id_;
        vector<HitLaidOut> last_frame_hits_;
        IdTable<i32> last_frame_hit_by_id_;
        /// Whether the element `index` of the last frame is under the point `point` (layout units), through its ancestors' transforms and clips.
        [[nodiscard]] bool hit_laid_out(i32 index, glm::vec2 point) const noexcept;
        [[nodiscard]] f32 mask_value_at(const UiMaskShape &mask, const ElementBounds &box, glm::vec2 point) const noexcept;
        /// The full test for the element named `id`: it is under `point` and nothing drawn above it is. Returns nullopt when the element is not
        /// under a transform or clip shape (the caller uses the ordinary test).
        [[nodiscard]] std::optional<bool> shaped_hit(const UString &id, glm::vec2 point) const noexcept;
        void record_hit(const ElementDecl &decl, const UiEffect *effect);
        /// The effect an element's shaped clip (`ClipConfig::follow_corners` / `path`) amounts to, on top of its declared effect; built once per
        /// distinct combination.
        struct ShapedClip {
            std::shared_ptr<const UiEffect> effect;
            std::shared_ptr<const UiEffect> base;
            std::shared_ptr<const UiEffect> path;
        };
        unordered_map<string, ShapedClip> shaped_clip_cache_;
        [[nodiscard]] std::shared_ptr<const UiEffect> shaped_clip_effect(const ElementDecl &decl);
        /// An element that draws something of its own and has no children (an image, a custom shader element, strokes, a chart).
        void record_leaf(const ElementDecl &decl, const UiEffect *effect = nullptr);
        /// The element's properties as the layout is told of them (null for none), kept alive until the frame is finished.
        [[nodiscard]] std::shared_ptr<const UiProperties> resolve_properties(const ElementDecl &decl);
        /// The floating z `decl` is sorted by: its own, plus (when attached to its parent) that of the floating panel it sits in.
        [[nodiscard]] i16 floating_z(const ElementDecl &decl) const noexcept;
        /// The effect `decl` is drawn with (its declared one under its shaped clip), kept alive for the frame, or null when it has none or it is
        /// invalid. Every element kind (containers, images, strokes, fills, custom shaders) goes through this, so an effect always applies.
        [[nodiscard]] std::shared_ptr<const UiEffect> resolve_effect(const ElementDecl &decl);
        /// The text element just opened inside the current element.
        void record_text_hit();
        HitTestMode hit_test_mode_ = HitTestMode::Css;
        MaskAlphaSampler mask_alpha_sampler_;
        /// What the last finished frame laid out, by element id hash: the box, and the press serial at the frame the element first
        /// appeared (so a click that was already underway when it opened is not "outside" it).
        struct LaidOutElement {
            ElementBounds box;
            u32 born_press = 0;
        };
        IdTable<LaidOutElement> last_frame_bounds_;
        struct NavTargets {
            bool collect = false;
            mutable std::vector<InteractionTarget> building;
            mutable IdTable<u8> seen;
            std::vector<InteractionTarget> last;
        };
        NavTargets nav_targets_;
        /// The table finished two frames ago, kept to be rebuilt into: the per-frame rebuild allocates nothing once it has settled.
        IdTable<LaidOutElement> spare_bounds_;


        vector<u32> current_frame_clip_ids_;
        IdTable<glm::vec2> last_frame_scroll_offsets_;
        IdTable<glm::vec2> spare_scroll_offsets_;


        ScrollSettings scroll_settings_{};
        glm::vec2 pending_scroll_delta_{0.0f};


        bool cursor_management_enabled_ = true;
        CursorIcon desired_cursor_ = CursorIcon::Default;


        vector<ZFrame> z_stack_{ZFrame{}};

        /// Counts press edges. An element remembers the count it was born under; a press with a higher one is a fresh click.
        u32 press_serial_ = 0;
        u8 click_count_ = 1;

        enum class DragPhase : u8 { None, Armed, Active };
        DragPhase drag_phase_ = DragPhase::None;
        /// The frame the button came up over an active drag: its info stays readable for this one frame, then clears.
        bool drag_ended_ = false;
        bool drag_dropped_ = false;
        f32 drag_threshold_ = 4.0f;
        u32 drag_source_key_ = 0;
        u64 drag_payload_ = 0;
        glm::vec2 drag_start_{0.0f};

        /// One tween, 53 bytes of state padded to a cache line so a lookup is one line and neighbors never share one.
        struct alignas(64) TweenState {
            glm::vec4 from{0.0f};
            glm::vec4 target{0.0f};
            EasingFn easing = nullptr;
            f32 elapsed = 0.0f;
            f32 duration = 0.0f;
            u32 touched_frame = 0;
            bool active = false;
        };
        IdTable<TweenState> tweens_;
        struct FollowEnd {
            f32 last_min = 0.0f; // the container's end (most negative offset) as of the last finished frame
            bool active = false;
        };
        IdTable<FollowEnd> follow_end_;
        bool relayout_requested_ = false;
        f32 delta_seconds_ = 0.0f;
        u32 frame_counter_ = 0;
        u32 active_tweens_ = 0;
        [[nodiscard]] glm::vec4 tween_lane(u32 key, glm::vec4 target, f32 duration, EasingFn easing) noexcept;
    };

} // namespace SFT::UI
