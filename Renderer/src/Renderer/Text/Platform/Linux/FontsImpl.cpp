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
            return Detail::posix_font_directories({"/etc/fonts/fonts.conf"},
                                                  {"/usr/share/fonts", "/usr/local/share/fonts", "/usr/share/X11/fonts",
                                                   // A Flatpak or Snap sandbox sees the host's fonts here.
                                                   "/run/host/fonts", "/run/host/local-fonts"});
        } catch (...) {
            return {"/usr/share/fonts", "/usr/local/share/fonts"};
        }
    }

    std::span<const char *const> platform_font_families(PlatformFontKind kind) noexcept { return Detail::posix_font_families(kind); }

    string platform_locale_tag() { return {}; }

} // namespace SFT::Text
