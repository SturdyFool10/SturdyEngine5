#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <span>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

using std::string;
using std::vector;

namespace SFT::Text {

    /// What a platform's own font set calls the fonts the engine wants for a purpose. Each platform backend (`Text/Platform/<OS>`) lists, per
    /// kind, the families it ships or commonly has installed, best first.
    enum class PlatformFontKind : u8 {
        /// The operating system's interface font (Segoe UI, SF, Cantarell).
        SystemUi,
        Sans,
        Serif,
        Mono,
        /// A colour emoji font.
        Emoji,
        /// Arrows, dingbats, miscellaneous symbols.
        Symbols,
        Math,
        CjkSimplified,
        CjkTraditional,
        CjkJapanese,
        CjkKorean,
        Count,
    };

    // -- Implemented once per platform (Text/Platform/<OS>/FontsImpl.cpp) ----------------------------------------------------------------

    /// Every directory this platform may keep fonts in, whether or not it exists on this machine. Most callers want `font_search_directories`.
    [[nodiscard]] vector<string> platform_font_directory_candidates() noexcept;

    /// The families this platform offers for `kind`, best first (the names are matched case- and spacing-insensitively). Empty on a platform
    /// with nothing to say, such as Web.
    [[nodiscard]] std::span<const char *const> platform_font_families(PlatformFontKind kind) noexcept;

    /// The user's locale tag as the operating system reports it (`zh-TW`, `ja-JP`), or an empty string to fall back on the environment.
    [[nodiscard]] string platform_locale_tag();

    // -- Shared --------------------------------------------------------------------------------------------------------------------------

    /// The directories this machine keeps fonts in: `platform_font_directory_candidates` reduced to those that exist, without duplicates,
    /// in search order.
    ///
    /// @note This function does not throw exceptions.
    [[nodiscard]] vector<string> font_search_directories() noexcept;

    /// The `<dir>` entries of a fontconfig file and of the `conf.d` directory beside it (`prefix="xdg"` and `~` expanded). Linux and FreeBSD
    /// have no registry of fonts, only fontconfig's list of where to look, so a user's custom font directory is only found this way.
    [[nodiscard]] vector<string> fontconfig_directories(std::string_view fonts_conf_path);

} // namespace SFT::Text
