#pragma once

// What Linux and FreeBSD (every non-Apple Unix with fontconfig) have in common: the same distributions' font packages, so the same family
// names. Included by Platform/Linux and Platform/FreeBSD only.

#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include <Renderer/Text/PlatformFonts.hpp>

namespace SFT::Text::Detail {

    inline std::span<const char *const> posix_font_families(PlatformFontKind kind) noexcept {
        static constexpr const char *system_ui[] = {"Cantarell", "Noto Sans", "Ubuntu", "Inter", "Roboto", "DejaVu Sans", "Liberation Sans"};
        static constexpr const char *sans[] = {"Noto Sans", "DejaVu Sans", "Liberation Sans", "Arimo", "Open Sans", "FreeSans"};
        static constexpr const char *serif[] = {"Noto Serif", "DejaVu Serif", "Liberation Serif", "Tinos", "FreeSerif"};
        static constexpr const char *mono[] = {"JetBrains Mono", "Noto Sans Mono", "DejaVu Sans Mono", "Liberation Mono", "Cousine", "FreeMono"};
        static constexpr const char *emoji[] = {"Noto Color Emoji", "Twemoji Mozilla", "Twitter Color Emoji", "JoyPixels", "EmojiOne Color",
                                                "Noto Emoji"};
        static constexpr const char *symbols[] = {"Noto Sans Symbols 2", "Noto Sans Symbols", "Symbola", "DejaVu Sans", "FreeSerif"};
        static constexpr const char *math[] = {"Noto Sans Math", "STIX Two Math", "Latin Modern Math", "DejaVu Math TeX Gyre", "DejaVu Sans"};
        static constexpr const char *cjk_sc[] = {"Noto Sans CJK SC", "Noto Sans SC", "Source Han Sans SC", "Source Han Sans CN", "WenQuanYi Micro Hei",
                                                 "WenQuanYi Zen Hei", "Droid Sans Fallback", "AR PL UMing CN"};
        static constexpr const char *cjk_tc[] = {"Noto Sans CJK TC", "Noto Sans TC", "Source Han Sans TC", "Source Han Sans TW",
                                                 "AR PL UMing TW", "WenQuanYi Micro Hei"};
        static constexpr const char *cjk_jp[] = {"Noto Sans CJK JP", "Noto Sans JP", "Source Han Sans JP", "IPAexGothic", "IPAGothic",
                                                 "TakaoPGothic", "VL Gothic"};
        static constexpr const char *cjk_kr[] = {"Noto Sans CJK KR", "Noto Sans KR", "Source Han Sans KR", "NanumGothic", "UnDotum"};
        switch (kind) {
        case PlatformFontKind::SystemUi: return system_ui;
        case PlatformFontKind::Sans: return sans;
        case PlatformFontKind::Serif: return serif;
        case PlatformFontKind::Mono: return mono;
        case PlatformFontKind::Emoji: return emoji;
        case PlatformFontKind::Symbols: return symbols;
        case PlatformFontKind::Math: return math;
        case PlatformFontKind::CjkSimplified: return cjk_sc;
        case PlatformFontKind::CjkTraditional: return cjk_tc;
        case PlatformFontKind::CjkJapanese: return cjk_jp;
        case PlatformFontKind::CjkKorean: return cjk_kr;
        case PlatformFontKind::Count: break;
        }
        return {};
    }

    /// The directories every fontconfig-based system shares, `extra_roots` being the ones its own packaging adds (`/usr/local/share/fonts`).
    /// Fontconfig's own configuration is consulted first so a distribution's or user's custom location is honoured.
    inline std::vector<std::string> posix_font_directories(std::initializer_list<const char *> fonts_conf_files,
                                                           std::initializer_list<const char *> extra_roots) {
        std::vector<std::string> directories;
        for (const char *conf : fonts_conf_files) {
            for (std::string &directory : fontconfig_directories(conf)) {
                directories.push_back(std::move(directory));
            }
        }
        for (const char *root : extra_roots) {
            directories.emplace_back(root);
        }

        const char *home = std::getenv("HOME");
        const bool have_home = home != nullptr && home[0] != '\0';
        if (const char *data_home = std::getenv("XDG_DATA_HOME"); data_home != nullptr && data_home[0] != '\0') {
            directories.push_back(std::string(data_home) + "/fonts");
        } else if (have_home) {
            directories.push_back(std::string(home) + "/.local/share/fonts");
        }
        if (have_home) {
            directories.push_back(std::string(home) + "/.fonts");
        }
        const char *data_dirs = std::getenv("XDG_DATA_DIRS");
        std::string list = data_dirs != nullptr && data_dirs[0] != '\0' ? data_dirs : "/usr/local/share:/usr/share";
        for (usize start = 0; start <= list.size();) {
            usize end = list.find(':', start);
            if (end == std::string::npos) {
                end = list.size();
            }
            if (end > start) {
                directories.push_back(list.substr(start, end - start) + "/fonts");
            }
            start = end + 1;
        }
        return directories;
    }

} // namespace SFT::Text::Detail
