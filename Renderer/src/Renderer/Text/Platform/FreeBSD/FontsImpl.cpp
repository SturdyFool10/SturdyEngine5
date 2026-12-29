#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <string>
#include <vector>
#pragma endregion

#include <Renderer/Text/Platform/PosixFonts.hpp>
#include <Renderer/Text/PlatformFonts.hpp>

using std::string;
using std::vector;

namespace SFT::Text {

    vector<string> platform_font_directory_candidates() noexcept {
        try {
            // FreeBSD keeps everything it did not ship itself under /usr/local (ports and packages), including fontconfig's configuration and
            // the X11 font tree that predates fontconfig.
            return Detail::posix_font_directories({"/usr/local/etc/fonts/fonts.conf", "/etc/fonts/fonts.conf"},
                                                  {"/usr/local/share/fonts", "/usr/share/fonts", "/usr/local/lib/X11/fonts",
                                                   "/usr/local/share/X11/fonts", "/usr/X11R6/lib/X11/fonts"});
        } catch (...) {
            return {"/usr/local/share/fonts", "/usr/share/fonts"};
        }
    }

    std::span<const char *const> platform_font_families(PlatformFontKind kind) noexcept { return Detail::posix_font_families(kind); }

    string platform_locale_tag() { return {}; }

} // namespace SFT::Text
