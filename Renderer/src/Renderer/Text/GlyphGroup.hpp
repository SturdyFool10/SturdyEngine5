#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <span>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

namespace SFT::Text {

    /// An inclusive range of Unicode scalar values.
    struct CodepointRange {
        char32_t first = 0;
        char32_t last = 0;
    };

    /// A family of writing systems a font is expected to cover as a whole. Most fonts cover Latin and little else; the groups are what
    /// the fallback chain is assembled from ("which installed font draws Thai?"), and what `FontCatalog` scores fonts against.
    enum class GlyphGroup : u8 {
        Latin,
        Greek,
        Cyrillic,
        Armenian,
        Georgian,
        Hebrew,
        Arabic,
        Devanagari,
        Bengali,
        Tamil,
        Thai,
        Lao,
        Myanmar,
        Khmer,
        Ethiopic,
        /// Hiragana and katakana.
        Kana,
        Hangul,
        /// Han ideographs plus CJK and full-width punctuation. Fonts rarely have them; which regional form a font draws is `CjkVariant`.
        Han,
        /// Arrows, technical symbols, box drawing, geometric shapes, miscellaneous symbols, dingbats.
        Symbols,
        /// Mathematical operators and alphanumerics.
        Math,
        Emoji,
        Count,
    };

    inline constexpr usize glyph_group_count = static_cast<usize>(GlyphGroup::Count);

    /// Regional form of the Han ideographs. The same code point is drawn differently in each, so a CJK font is chosen per variant.
    enum class CjkVariant : u8 {
        Simplified,
        Traditional,
        Japanese,
        Korean,
    };

    /// The code points a font face has glyphs for, as sorted non-overlapping ranges (a CJK face's 30,000 code points are a few thousand
    /// ranges). Built once when the face is catalogued, so coverage questions never reopen the font.
    class FontCoverage {
      public:
        FontCoverage() = default;
        /// `ranges` must be sorted and non-overlapping.
        explicit FontCoverage(std::vector<CodepointRange> ranges) : ranges_(std::move(ranges)) {}

        [[nodiscard]] bool contains(char32_t codepoint) const noexcept;
        /// How many code points of `group` the font has, as a fraction of the group's size (0 for an empty font, 1 for a complete one).
        [[nodiscard]] f32 fraction_of(GlyphGroup group) const noexcept;
        /// The number of code points in the font.
        [[nodiscard]] u32 size() const noexcept;
        [[nodiscard]] std::span<const CodepointRange> ranges() const noexcept { return ranges_; }

      private:
        std::vector<CodepointRange> ranges_;
    };

    /// The ranges that make up `group`, sorted ascending and non-overlapping.
    [[nodiscard]] std::span<const CodepointRange> glyph_group_ranges(GlyphGroup group) noexcept;

    /// How many code points `glyph_group_ranges(group)` spans (the denominator of a coverage fraction).
    [[nodiscard]] u32 glyph_group_size(GlyphGroup group) noexcept;

    /// The group `codepoint` belongs to, or `GlyphGroup::Count` when it is in none of them (controls, private use, rare scripts).
    [[nodiscard]] GlyphGroup glyph_group_of(char32_t codepoint) noexcept;

    /// A stable lower-case name ("han", "emoji", ...), for logs and settings.
    [[nodiscard]] std::string_view glyph_group_name(GlyphGroup group) noexcept;

    /// The group called `name` (case-insensitive), or `GlyphGroup::Count`.
    [[nodiscard]] GlyphGroup glyph_group_from_name(std::string_view name) noexcept;

    /// Every group a general-purpose fallback chain tries, most commonly needed first.
    [[nodiscard]] std::span<const GlyphGroup> default_fallback_groups() noexcept;

    /// The CJK variant implied by a BCP 47 / POSIX locale tag (`zh-TW`, `zh_CN.UTF-8`, `ja_JP`, `ko`); Simplified when the tag says nothing.
    [[nodiscard]] CjkVariant cjk_variant_for_locale(std::string_view locale_tag) noexcept;

    /// The user's locale as a tag (`LC_ALL`, `LC_MESSAGES`, `LANG`, or the platform's own setting), or an empty string.
    [[nodiscard]] std::string current_locale_tag();

} // namespace SFT::Text
