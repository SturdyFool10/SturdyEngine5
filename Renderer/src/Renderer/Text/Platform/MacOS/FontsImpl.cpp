#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <cstdlib>
#include <string>
#include <vector>
#pragma endregion

#include <Renderer/Text/PlatformFonts.hpp>

using std::string;
using std::vector;

namespace SFT::Text {

    vector<string> platform_font_directory_candidates() noexcept {
        try {
            vector<string> directories{
                "/System/Library/Fonts",
                "/System/Library/Fonts/Supplemental",
                "/Library/Fonts",
                // Since macOS 10.15 the fonts the OS downloads on demand (PingFang, Hiragino, Noto, ...) live in asset bundles rather than in
                // /System/Library/Fonts; the per-version directory names differ, so the bundle root is walked (the scan skips non-fonts).
                "/System/Library/AssetsV2/com_apple_MobileAsset_Font7",
                "/System/Library/AssetsV2/com_apple_MobileAsset_Font6",
                "/System/Library/AssetsV2/com_apple_MobileAsset_Font5",
                "/System/Library/AssetsV2/com_apple_MobileAsset_Font4",
                "/System/Library/AssetsV2/com_apple_MobileAsset_Font3",
                "/Network/Library/Fonts",
            };
            if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
                directories.emplace_back(string(home) + "/Library/Fonts");
            }
            return directories;
        } catch (...) {
            return {"/System/Library/Fonts", "/Library/Fonts"};
        }
    }

    std::span<const char *const> platform_font_families(PlatformFontKind kind) noexcept {
        static constexpr const char *system_ui[] = {"SF Pro", "SF NS", "Helvetica Neue", "Helvetica"};
        static constexpr const char *sans[] = {"Helvetica Neue", "Helvetica", "Arial", "Lucida Grande"};
        static constexpr const char *serif[] = {"New York", "Times New Roman", "Times", "Georgia"};
        static constexpr const char *mono[] = {"SF Mono", "Menlo", "Monaco", "Courier New", "Courier"};
        static constexpr const char *emoji[] = {"Apple Color Emoji"};
        static constexpr const char *symbols[] = {"Apple Symbols", "Zapf Dingbats", "Menlo"};
        static constexpr const char *math[] = {"STIX Two Math", "STIXGeneral", "Apple Symbols"};
        static constexpr const char *cjk_sc[] = {"PingFang SC", "Hiragino Sans GB", "STHeiti", "Heiti SC", "Songti SC"};
        static constexpr const char *cjk_tc[] = {"PingFang TC", "PingFang HK", "Heiti TC", "Songti TC"};
        static constexpr const char *cjk_jp[] = {"Hiragino Sans", "Hiragino Kaku Gothic ProN", "Hiragino Kaku Gothic Pro", "Osaka"};
        static constexpr const char *cjk_kr[] = {"Apple SD Gothic Neo", "AppleGothic", "AppleMyungjo"};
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

    // A GUI app launched from Finder has no LANG, but AppleLanguages is not reachable without CoreFoundation; the shared fallback reads the
    // environment, and an application that knows better calls `FontManager::set_cjk_variant`.
    string platform_locale_tag() { return {}; }

} // namespace SFT::Text
