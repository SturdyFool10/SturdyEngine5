#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <string>
#include <vector>
#pragma endregion

#include <Renderer/Text/PlatformFonts.hpp>

using std::string;
using std::vector;

namespace SFT::Text {

    /// Emscripten has no real filesystem to scan, so there is nothing to find: the embedded Maple fonts are the whole font set on Web.
    vector<string> platform_font_directory_candidates() noexcept { return {}; }

    std::span<const char *const> platform_font_families(PlatformFontKind) noexcept { return {}; }

    string platform_locale_tag() { return {}; }

} // namespace SFT::Text
