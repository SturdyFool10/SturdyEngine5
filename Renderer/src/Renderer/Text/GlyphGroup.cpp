#include <Renderer/Text/GlyphGroup.hpp>

#pragma region Imports
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <iterator>
#pragma endregion

#include <Renderer/Text/PlatformFonts.hpp>

namespace SFT::Text {

    namespace {

        constexpr CodepointRange latin[] = {{0x0020, 0x007E}, {0x00A0, 0x017F}, {0x1E00, 0x1EFF}};
        constexpr CodepointRange greek[] = {{0x0370, 0x03FF}};
        constexpr CodepointRange cyrillic[] = {{0x0400, 0x04FF}};
        constexpr CodepointRange armenian[] = {{0x0531, 0x058F}};
        constexpr CodepointRange georgian[] = {{0x10A0, 0x10FF}};
        constexpr CodepointRange hebrew[] = {{0x0591, 0x05F4}};
        constexpr CodepointRange arabic[] = {{0x0600, 0x06FF}, {0x0750, 0x077F}};
        constexpr CodepointRange devanagari[] = {{0x0900, 0x097F}};
        constexpr CodepointRange bengali[] = {{0x0980, 0x09FF}};
        constexpr CodepointRange tamil[] = {{0x0B80, 0x0BFF}};
        constexpr CodepointRange thai[] = {{0x0E01, 0x0E5B}};
        constexpr CodepointRange lao[] = {{0x0E81, 0x0EDF}};
        constexpr CodepointRange myanmar[] = {{0x1000, 0x109F}};
        constexpr CodepointRange khmer[] = {{0x1780, 0x17FF}};
        constexpr CodepointRange ethiopic[] = {{0x1200, 0x137F}};
        constexpr CodepointRange kana[] = {{0x3041, 0x30FF}};
        constexpr CodepointRange hangul[] = {{0x1100, 0x11FF}, {0xAC00, 0xD7A3}};
        constexpr CodepointRange han[] = {{0x3000, 0x303F}, {0x4E00, 0x9FFF}, {0xFF01, 0xFF60}};
        constexpr CodepointRange symbols[] = {{0x2190, 0x21FF}, {0x2300, 0x23FF}, {0x2500, 0x25FF}, {0x2600, 0x26FF}, {0x2700, 0x27BF}};
        constexpr CodepointRange math[] = {{0x2200, 0x22FF}, {0x27C0, 0x27EF}, {0x2A00, 0x2AFF}, {0x1D400, 0x1D7FF}};
        constexpr CodepointRange emoji[] = {{0x1F300, 0x1F64F}, {0x1F680, 0x1F6FF}, {0x1F900, 0x1F9FF}};

        struct GroupInfo {
            std::span<const CodepointRange> ranges;
            std::string_view name;
        };

        const std::array<GroupInfo, glyph_group_count> &groups() {
            static const std::array<GroupInfo, glyph_group_count> table{{
                {latin, "latin"},
                {greek, "greek"},
                {cyrillic, "cyrillic"},
                {armenian, "armenian"},
                {georgian, "georgian"},
                {hebrew, "hebrew"},
                {arabic, "arabic"},
                {devanagari, "devanagari"},
                {bengali, "bengali"},
                {tamil, "tamil"},
                {thai, "thai"},
                {lao, "lao"},
                {myanmar, "myanmar"},
                {khmer, "khmer"},
                {ethiopic, "ethiopic"},
                {kana, "kana"},
                {hangul, "hangul"},
                {han, "han"},
                {symbols, "symbols"},
                {math, "math"},
                {emoji, "emoji"},
            }};
            return table;
        }

        char lower(char c) noexcept { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

    } // namespace

    bool FontCoverage::contains(char32_t codepoint) const noexcept {
        const auto it = std::ranges::upper_bound(ranges_, codepoint, {}, &CodepointRange::first);
        return it != ranges_.begin() && std::prev(it)->last >= codepoint;
    }

    f32 FontCoverage::fraction_of(GlyphGroup group) const noexcept {
        const u32 total = glyph_group_size(group);
        if (total == 0 || ranges_.empty()) {
            return 0.0f;
        }
        u64 covered = 0;
        for (const CodepointRange &wanted : glyph_group_ranges(group)) {
            // First font range that may reach `wanted`, then walk while they still overlap it.
            auto it = std::ranges::lower_bound(ranges_, wanted.first, {}, &CodepointRange::last);
            for (; it != ranges_.end() && it->first <= wanted.last; ++it) {
                const char32_t low = std::max(it->first, wanted.first);
                const char32_t high = std::min(it->last, wanted.last);
                covered += static_cast<u64>(high - low + 1);
            }
        }
        return static_cast<f32>(covered) / static_cast<f32>(total);
    }

    u32 FontCoverage::size() const noexcept {
        u64 total = 0;
        for (const CodepointRange &range : ranges_) {
            total += static_cast<u64>(range.last - range.first + 1);
        }
        return static_cast<u32>(total);
    }

    std::span<const CodepointRange> glyph_group_ranges(GlyphGroup group) noexcept {
        const auto index = static_cast<usize>(group);
        return index < glyph_group_count ? groups()[index].ranges : std::span<const CodepointRange>{};
    }

    u32 glyph_group_size(GlyphGroup group) noexcept {
        u32 total = 0;
        for (const CodepointRange &range : glyph_group_ranges(group)) {
            total += static_cast<u32>(range.last - range.first + 1);
        }
        return total;
    }

    GlyphGroup glyph_group_of(char32_t codepoint) noexcept {
        for (usize i = 0; i < glyph_group_count; ++i) {
            for (const CodepointRange &range : groups()[i].ranges) {
                if (codepoint >= range.first && codepoint <= range.last) {
                    return static_cast<GlyphGroup>(i);
                }
            }
        }
        return GlyphGroup::Count;
    }

    std::string_view glyph_group_name(GlyphGroup group) noexcept {
        const auto index = static_cast<usize>(group);
        return index < glyph_group_count ? groups()[index].name : std::string_view{"other"};
    }

    GlyphGroup glyph_group_from_name(std::string_view name) noexcept {
        for (usize i = 0; i < glyph_group_count; ++i) {
            const std::string_view candidate = groups()[i].name;
            if (candidate.size() == name.size() &&
                std::equal(candidate.begin(), candidate.end(), name.begin(), [](char a, char b) { return a == lower(b); })) {
                return static_cast<GlyphGroup>(i);
            }
        }
        return GlyphGroup::Count;
    }

    std::span<const GlyphGroup> default_fallback_groups() noexcept {
        // Scripts a game or tool most often meets first. Latin, Greek and Cyrillic come last: the primary font almost always has them, and the
        // chain only spends a slot on them when it does not.
        static constexpr GlyphGroup order[] = {
            GlyphGroup::Han,      GlyphGroup::Kana,     GlyphGroup::Hangul,   GlyphGroup::Symbols, GlyphGroup::Math,
            GlyphGroup::Arabic,   GlyphGroup::Hebrew,   GlyphGroup::Devanagari, GlyphGroup::Bengali, GlyphGroup::Tamil,
            GlyphGroup::Thai,     GlyphGroup::Lao,      GlyphGroup::Khmer,    GlyphGroup::Myanmar, GlyphGroup::Georgian,
            GlyphGroup::Armenian, GlyphGroup::Ethiopic, GlyphGroup::Cyrillic, GlyphGroup::Greek,   GlyphGroup::Latin,
        };
        return order;
    }

    CjkVariant cjk_variant_for_locale(std::string_view tag) noexcept {
        std::string lowered;
        lowered.reserve(tag.size());
        for (const char c : tag) {
            lowered.push_back(c == '_' ? '-' : lower(c));
        }
        const auto starts_with = [&](std::string_view prefix) { return lowered.starts_with(prefix); };
        if (starts_with("ja")) {
            return CjkVariant::Japanese;
        }
        if (starts_with("ko")) {
            return CjkVariant::Korean;
        }
        if (starts_with("zh")) {
            if (lowered.find("-tw") != std::string::npos || lowered.find("-hk") != std::string::npos ||
                lowered.find("-mo") != std::string::npos || lowered.find("hant") != std::string::npos) {
                return CjkVariant::Traditional;
            }
        }
        return CjkVariant::Simplified;
    }

    std::string current_locale_tag() {
        if (std::string platform = platform_locale_tag(); !platform.empty()) {
            return platform;
        }
        for (const char *name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
            if (const char *value = std::getenv(name); value != nullptr && value[0] != '\0' && std::string_view{value} != "C" &&
                                                       std::string_view{value} != "POSIX") {
                return value;
            }
        }
        return {};
    }

} // namespace SFT::Text
