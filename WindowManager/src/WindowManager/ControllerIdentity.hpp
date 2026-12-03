#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <string>
#include <string_view>
#pragma endregion

#include <WindowManager/Gamepad.hpp>
#include <WindowManager/GamepadFeatures.hpp>

// Which brand of controller a pad is, and which family of button glyphs it matches, for on-screen prompts: an app that ships glyph art asks
// for `identify(id)` and shows `glyph_id(identity.glyphs, button)`. The answer is the closest match, not a promise: a pad that reports a
// PlayStation layout through a third-party chip is still a PlayStation pad as far as its buttons go, and `confidence` says how sure we are.
namespace SFT::WindowManager::Gamepads {

    /// The maker of the pad, as far as the vendor id (or, failing that, the name) says. `Unknown` when neither does.
    enum class Brand : u8 {
        Unknown,
        Microsoft,
        Sony,
        Nintendo,
        Valve,
        EightBitDo,
        Logitech,
        Razer,
        PowerA,
        Hori,
        Pdp,
        MadCatz,
        Thrustmaster,
        Google,
        Amazon,
        GameSir,
        Hyperkin,
        Other,
    };

    /// The button glyphs the pad's buttons are drawn with. Every set is the one a player holding that pad expects to see.
    enum class GlyphSet : u8 {
        /// No better match: the Xbox layout, which is what a pad nobody knows is overwhelmingly like.
        Generic,
        Xbox360,
        XboxOne,
        XboxSeries,
        PlayStation3,
        PlayStation4,
        PlayStation5,
        SwitchPro,
        JoyCon,
        GameCube,
        SteamController,
        SteamDeck,
        Stadia,
        Luna,
    };

    /// Where the four face buttons put their labels: `South` is the bottom button, which an Xbox pad prints A, a PlayStation pad Cross and a
    /// Nintendo pad B.
    enum class FaceLayout : u8 { Xbox, PlayStation, Nintendo };

    /// How sure `identify` is, best first.
    enum class Confidence : u8 {
        /// Nothing matched; the answer is the generic default.
        Guess,
        /// The vendor id alone, or the product name alone.
        Vendor,
        /// The product name, or the pad kind the driver reported.
        Name,
        /// The vendor and product ids are a known model.
        Exact,
    };

    struct Identity {
        Brand brand = Brand::Unknown;
        GlyphSet glyphs = GlyphSet::Generic;
        Family family = Family::Unknown;
        FaceLayout layout = FaceLayout::Xbox;
        Confidence confidence = Confidence::Guess;
        u16 vendor = 0;
        u16 product = 0;
        /// "Sony", "Microsoft", "8BitDo", ... ("" for Unknown).
        std::string brand_name;
        /// "DualSense", "Xbox Series controller", "Switch Pro Controller", ... when the model is known, else "".
        std::string model;
        /// True when the pad presents as another brand's (its vendor is a known maker, but not the brand whose glyphs it matches): an 8BitDo in
        /// Switch mode, a third-party PlayStation-style pad. `brand` is still the maker.
        bool emulates = false;
        /// Why: "product id 054c:0ce6 is a DualSense", "name contains 'xbox'", "driver reported a PlayStation 4 pad", ...
        std::string reason;
    };

    /// The closest match for a pad described by its ids, name and driver-reported kind. Pure: no device needed.
    [[nodiscard]] Identity identify(u16 vendor, u16 product, std::string_view name, DeviceKind kind) noexcept;
    /// The closest match for a connected pad; `Unknown` brand and a generic glyph set for a pad that is not there.
    [[nodiscard]] Identity identify(u32 id) noexcept;

    [[nodiscard]] std::string_view brand_name(Brand brand) noexcept;
    [[nodiscard]] std::string_view glyph_set_name(GlyphSet glyphs) noexcept;
    /// The pad kind whose button names and labels `glyphs` follows.
    [[nodiscard]] DeviceKind glyph_set_kind(GlyphSet glyphs) noexcept;
    [[nodiscard]] FaceLayout layout_of(GlyphSet glyphs) noexcept;

    /// A stable name for one glyph of a set, to look an asset up by: "playstation_5/cross", "xbox_series/a", "switch_pro/b", "xbox_360/back",
    /// "steam_deck/l4". Lowercase, words joined by underscores. Apps map these to their own art.
    [[nodiscard]] std::string glyph_id(GlyphSet glyphs, Button button);
    [[nodiscard]] std::string glyph_id(GlyphSet glyphs, Axis axis);

} // namespace SFT::WindowManager::Gamepads
