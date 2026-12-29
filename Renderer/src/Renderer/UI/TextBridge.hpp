#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <Renderer/UI/SEClay/SEClay.h>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#pragma endregion

#include <Renderer/Text/Text.hpp>

#include <Renderer/UI/Style.hpp>

using std::span;
using std::string;
using std::string_view;
using std::unordered_map;
using std::vector;


namespace SFT::UI {


    struct CachedShape {
        Text::ShapedLine shaped;
        f32 width_px = 0.0f;
        f32 height_px = 0.0f;
        const Text::FontStack *fonts = nullptr;
        /// `TextBridge::frame_` of the last frame that asked for this shape; entries idle for a while are dropped.
        u64 last_used_frame = 0;
    };

    class TextBridge {
      public:


        /// Registers font using the supplied arguments and current state.
        ///
        /// @param font_id Identifier of the target object or resource.
        /// @param font `font` value used by the operation.
        /// @param emoji_fallback Fallback value used when the primary value is unavailable.
        /// @param fallbacks Fallback value used when the primary value is unavailable.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void register_font(FontId font_id, const Text::Font &font, const Text::Font *emoji_fallback = nullptr,
                           span<const Text::Font *const> fallbacks = {}, bool emoji_is_color = true);

        /// Registers a stack assembled by `Text::FontManager` (primary, emoji, script fallbacks) under `font_id`. The bridge keeps the stack
        /// alive for as long as the id uses it, and an identical re-registration (the per-frame replay) is a no-op.
        void register_font_stack(FontId font_id, std::shared_ptr<const Text::ResolvedFontStack> stack);

        /// OpenType features for every run shaped with `font_id`, as a comma-separated list (`kern,liga,-calt,onum`,
        /// `ss01=1`; same syntax as `Text::shape_line_with_fallback`). Empty = the font's defaults. A change re-shapes
        /// text using the id on the next frame.
        void set_font_features(FontId font_id, string_view comma_separated_features);

        /// The BCP 47 language (`ja`, `tr`, `zh-Hant`) text in `font_id` is shaped for, so language-specific forms (`locl`) apply.
        void set_font_language(FontId font_id, string_view language);

        /// Forgets `font_id` and its cached shapes. Text still using it reports a missing font until re-registered.
        void unregister_font(FontId font_id);

        /// Performs the font stack operation for `TextBridge` using the supplied arguments.
        ///
        /// @param font_id Identifier of the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const Text::FontStack *font_stack(FontId font_id) const noexcept;


        /// Performs the begin frame operation for `TextBridge` using the supplied arguments.
        ///
        /// @note This function does not throw exceptions.
        void begin_frame() noexcept;


        /// Shapes and cache using the supplied arguments and current state.
        ///
        /// @param style `style` value used by the operation.
        /// @param utf8_content `utf8_content` value used by the operation.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] const CachedShape *shape_and_cache(const TextStyle &style, string_view utf8_content);


        /// Performs the measure callback operation for `TextBridge` using the supplied arguments.
        ///
        /// @param text Text consumed by the operation.
        /// @param config Configuration values controlling the operation.
        /// @param user_data Data consumed or referenced by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static SEClay_Dimensions measure_callback(SEClay_StringSlice text, SEClay_TextElementConfig *config,
                                                               void *user_data);

        /// Controls whether an unregistered font id 0 falls back to the embedded default font.
        void set_load_default_font(bool enabled) noexcept { load_default_font_ = enabled; }

      private:
        /// Performs the measure operation for `TextBridge` using the supplied arguments.
        ///
        /// @param text Text consumed by the operation.
        /// @param config Configuration values controlling the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] SEClay_Dimensions measure(SEClay_StringSlice text, const SEClay_TextElementConfig &config);

        struct FontEntry {
            FontId id = 0;
            /// Bumped whenever a re-registration changes the fonts behind `id`. It is folded into the 64-bit font ids the
            /// glyph/outline caches key on, so glyphs rasterized from the old font can never be served for the new one.
            u16 generation = 0;
            /// See `set_font_features`.
            string features;
            /// See `set_font_language`.
            string language;
            Text::FontStack stack{};


            vector<Text::FallbackFont> owned_fallbacks;
            /// Set when the fonts came from `register_font_stack`: keeps them alive.
            std::shared_ptr<const Text::ResolvedFontStack> owner;
        };

        struct ShapeCacheKey {
            FontId font_id = 0;
            u16 font_size = 0;
            u16 letter_spacing = 0;
            string content;
            /// Compares the operands for equality.
            ///
            /// @return Returns `true` when the operands compare equal; otherwise returns `false`.
            /// @note This function does not throw exceptions.
            [[nodiscard]] friend bool operator==(const ShapeCacheKey &, const ShapeCacheKey &) = default;
        };

        /// A `ShapeCacheKey` that borrows its text, for looking a shape up without copying the string: a lookup runs for every text element of
        /// every frame and almost always hits, and copying a string longer than the small-string buffer allocates.
        struct ShapeCacheKeyView {
            FontId font_id = 0;
            u16 font_size = 0;
            u16 letter_spacing = 0;
            std::string_view content;
        };

        struct ShapeCacheKeyHash {
            using is_transparent = void;
            /// Invokes the callable behavior provided by `ShapeCacheKeyHash`; the two overloads hash equal keys equally.
            ///
            /// @param key Key used to identify the requested entry.
            ///
            /// @return Returns the value produced by the operation.
            /// @note This function does not throw exceptions.
            [[nodiscard]] usize operator()(const ShapeCacheKey &key) const noexcept;
            [[nodiscard]] usize operator()(const ShapeCacheKeyView &key) const noexcept;
        };

        struct ShapeCacheKeyEqual {
            using is_transparent = void;
            [[nodiscard]] bool operator()(const ShapeCacheKey &a, const ShapeCacheKey &b) const noexcept { return a == b; }
            [[nodiscard]] bool operator()(const ShapeCacheKey &a, const ShapeCacheKeyView &b) const noexcept {
                return a.font_id == b.font_id && a.font_size == b.font_size && a.letter_spacing == b.letter_spacing && a.content == b.content;
            }
            [[nodiscard]] bool operator()(const ShapeCacheKeyView &a, const ShapeCacheKey &b) const noexcept { return (*this)(b, a); }
        };

        /// Finds font in the available state.
        ///
        /// @param id Identifier of the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const FontEntry *find_font(FontId id) const noexcept;

        /// Registers the embedded default font under id 0 the first time text asks for an id nobody
        /// registered, so a caller that never calls `register_font` still gets text.
        ///
        /// @return Returns the entry for font 0, or `nullptr` when the default font cannot load.
        const FontEntry *ensure_default_font();

        vector<FontEntry> fonts_;
        bool default_font_attempted_ = false;
        bool load_default_font_ = true;
        /// Font ids already reported as missing, so a bad id logs once instead of once per label.
        std::set<FontId> reported_missing_fonts_;
        unordered_map<ShapeCacheKey, CachedShape, ShapeCacheKeyHash, ShapeCacheKeyEqual> cache_;
        /// Frames begun so far; the age `CachedShape::last_used_frame` is measured against.
        u64 frame_ = 0;
    };

} // namespace SFT::UI
