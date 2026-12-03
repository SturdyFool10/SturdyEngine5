#include <WindowManager/ControllerIdentity.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>

namespace SFT::WindowManager::Gamepads {

    namespace {

        struct VendorRow {
            u16 vendor;
            Brand brand;
        };

        // USB vendor ids of the makers of pads. A pad from a vendor not listed is Brand::Unknown (or Other when its name says something).
        constexpr std::array<VendorRow, 22> kVendors{{
            {0x045e, Brand::Microsoft},
            {0x054c, Brand::Sony},
            {0x057e, Brand::Nintendo},
            {0x28de, Brand::Valve},
            {0x2dc8, Brand::EightBitDo},
            {0x046d, Brand::Logitech},
            {0x1532, Brand::Razer},
            {0x20d6, Brand::PowerA},
            {0x24c6, Brand::PowerA},
            {0x0f0d, Brand::Hori},
            {0x0e6f, Brand::Pdp},
            {0x0738, Brand::MadCatz},
            {0x044f, Brand::Thrustmaster},
            {0x18d1, Brand::Google},
            {0x1949, Brand::Amazon},
            {0x3537, Brand::GameSir},
            {0x2e24, Brand::Hyperkin},
            {0x1bad, Brand::Other}, // Harmonix / Mad Catz rebadges
            {0x2563, Brand::Other}, // ShanWan
            {0x0079, Brand::Other}, // DragonRise generic
            {0x0810, Brand::Other}, // Personal Communication Systems generic
            {0x1209, Brand::Other}, // open-hardware pads
        }};

        struct ProductRow {
            u16 vendor;
            u16 product;
            GlyphSet glyphs;
            const char *model;
        };

        constexpr std::array<ProductRow, 34> kProducts{{
            {0x054c, 0x0ce6, GlyphSet::PlayStation5, "DualSense"},
            {0x054c, 0x0df2, GlyphSet::PlayStation5, "DualSense Edge"},
            {0x054c, 0x05c4, GlyphSet::PlayStation4, "DualShock 4"},
            {0x054c, 0x09cc, GlyphSet::PlayStation4, "DualShock 4 (2nd generation)"},
            {0x054c, 0x0ba0, GlyphSet::PlayStation4, "DualShock 4 USB wireless adapter"},
            {0x054c, 0x0268, GlyphSet::PlayStation3, "DualShock 3 / Sixaxis"},
            {0x045e, 0x028e, GlyphSet::Xbox360, "Xbox 360 controller"},
            {0x045e, 0x028f, GlyphSet::Xbox360, "Xbox 360 controller (play and charge)"},
            {0x045e, 0x0291, GlyphSet::Xbox360, "Xbox 360 wireless receiver"},
            {0x045e, 0x02a1, GlyphSet::Xbox360, "Xbox 360 wireless controller"},
            {0x045e, 0x0719, GlyphSet::Xbox360, "Xbox 360 wireless receiver"},
            {0x045e, 0x02d1, GlyphSet::XboxOne, "Xbox One controller"},
            {0x045e, 0x02dd, GlyphSet::XboxOne, "Xbox One controller"},
            {0x045e, 0x02e3, GlyphSet::XboxOne, "Xbox One Elite controller"},
            {0x045e, 0x02ea, GlyphSet::XboxOne, "Xbox One S controller"},
            {0x045e, 0x02fd, GlyphSet::XboxOne, "Xbox One S controller (Bluetooth)"},
            {0x045e, 0x0b00, GlyphSet::XboxSeries, "Xbox Elite Series 2 controller"},
            {0x045e, 0x0b05, GlyphSet::XboxSeries, "Xbox Elite Series 2 controller (Bluetooth)"},
            {0x045e, 0x0b12, GlyphSet::XboxSeries, "Xbox Series controller"},
            {0x045e, 0x0b13, GlyphSet::XboxSeries, "Xbox Series controller (Bluetooth)"},
            {0x045e, 0x0b20, GlyphSet::XboxSeries, "Xbox Series controller (Bluetooth)"},
            {0x045e, 0x0b21, GlyphSet::XboxSeries, "Xbox Adaptive Controller"},
            {0x057e, 0x2009, GlyphSet::SwitchPro, "Switch Pro Controller"},
            {0x057e, 0x2006, GlyphSet::JoyCon, "Joy-Con (L)"},
            {0x057e, 0x2007, GlyphSet::JoyCon, "Joy-Con (R)"},
            {0x057e, 0x200e, GlyphSet::JoyCon, "Joy-Con charging grip"},
            {0x057e, 0x2017, GlyphSet::SwitchPro, "SNES controller (Nintendo Switch Online)"},
            {0x057e, 0x2019, GlyphSet::SwitchPro, "N64 controller (Nintendo Switch Online)"},
            {0x057e, 0x0337, GlyphSet::GameCube, "GameCube controller adapter"},
            {0x28de, 0x1102, GlyphSet::SteamController, "Steam Controller"},
            {0x28de, 0x1142, GlyphSet::SteamController, "Steam Controller (wireless)"},
            {0x28de, 0x1205, GlyphSet::SteamDeck, "Steam Deck"},
            {0x28de, 0x11ff, GlyphSet::SteamDeck, "Steam Deck (virtual pad)"},
            {0x18d1, 0x9400, GlyphSet::Stadia, "Stadia controller"},
        }};

        [[nodiscard]] Brand brand_of_vendor(u16 vendor) noexcept {
            for (const VendorRow &row : kVendors) {
                if (row.vendor == vendor) {
                    return row.brand;
                }
            }
            return Brand::Unknown;
        }

        [[nodiscard]] std::string lower(std::string_view text) {
            std::string out{text};
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        [[nodiscard]] bool has(const std::string &haystack, std::string_view needle) noexcept {
            return haystack.find(needle) != std::string::npos;
        }

        [[nodiscard]] GlyphSet glyphs_of_kind(DeviceKind kind, bool &found) noexcept {
            found = true;
            switch (kind) {
                case DeviceKind::Xbox360: return GlyphSet::Xbox360;
                case DeviceKind::XboxOne: return GlyphSet::XboxOne;
                case DeviceKind::Ps3: return GlyphSet::PlayStation3;
                case DeviceKind::Ps4: return GlyphSet::PlayStation4;
                case DeviceKind::Ps5: return GlyphSet::PlayStation5;
                case DeviceKind::SwitchPro: return GlyphSet::SwitchPro;
                case DeviceKind::JoyConLeft:
                case DeviceKind::JoyConRight:
                case DeviceKind::JoyConPair: return GlyphSet::JoyCon;
                case DeviceKind::GameCube: return GlyphSet::GameCube;
                case DeviceKind::Steam: return GlyphSet::SteamController;
                default: found = false; return GlyphSet::Generic;
            }
        }

        /// The brand whose glyphs `glyphs` are, for pads whose vendor says nothing.
        [[nodiscard]] Brand brand_of_glyphs(GlyphSet glyphs) noexcept {
            switch (glyphs) {
                case GlyphSet::Xbox360:
                case GlyphSet::XboxOne:
                case GlyphSet::XboxSeries: return Brand::Microsoft;
                case GlyphSet::PlayStation3:
                case GlyphSet::PlayStation4:
                case GlyphSet::PlayStation5: return Brand::Sony;
                case GlyphSet::SwitchPro:
                case GlyphSet::JoyCon:
                case GlyphSet::GameCube: return Brand::Nintendo;
                case GlyphSet::SteamController:
                case GlyphSet::SteamDeck: return Brand::Valve;
                case GlyphSet::Stadia: return Brand::Google;
                case GlyphSet::Luna: return Brand::Amazon;
                default: return Brand::Unknown;
            }
        }

        [[nodiscard]] std::string slug(std::string text) {
            std::string out;
            for (const char c : text) {
                if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
                    out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                } else if (!out.empty() && out.back() != '_') {
                    out += '_';
                }
            }
            while (!out.empty() && out.back() == '_') {
                out.pop_back();
            }
            return out;
        }

    } // namespace

    std::string_view brand_name(Brand brand) noexcept {
        switch (brand) {
            case Brand::Microsoft: return "Microsoft";
            case Brand::Sony: return "Sony";
            case Brand::Nintendo: return "Nintendo";
            case Brand::Valve: return "Valve";
            case Brand::EightBitDo: return "8BitDo";
            case Brand::Logitech: return "Logitech";
            case Brand::Razer: return "Razer";
            case Brand::PowerA: return "PowerA";
            case Brand::Hori: return "Hori";
            case Brand::Pdp: return "PDP";
            case Brand::MadCatz: return "Mad Catz";
            case Brand::Thrustmaster: return "Thrustmaster";
            case Brand::Google: return "Google";
            case Brand::Amazon: return "Amazon";
            case Brand::GameSir: return "GameSir";
            case Brand::Hyperkin: return "Hyperkin";
            case Brand::Other: return "Other";
            default: return "";
        }
    }

    std::string_view glyph_set_name(GlyphSet glyphs) noexcept {
        switch (glyphs) {
            case GlyphSet::Xbox360: return "xbox_360";
            case GlyphSet::XboxOne: return "xbox_one";
            case GlyphSet::XboxSeries: return "xbox_series";
            case GlyphSet::PlayStation3: return "playstation_3";
            case GlyphSet::PlayStation4: return "playstation_4";
            case GlyphSet::PlayStation5: return "playstation_5";
            case GlyphSet::SwitchPro: return "switch_pro";
            case GlyphSet::JoyCon: return "joycon";
            case GlyphSet::GameCube: return "gamecube";
            case GlyphSet::SteamController: return "steam_controller";
            case GlyphSet::SteamDeck: return "steam_deck";
            case GlyphSet::Stadia: return "stadia";
            case GlyphSet::Luna: return "luna";
            default: return "generic";
        }
    }

    DeviceKind glyph_set_kind(GlyphSet glyphs) noexcept {
        switch (glyphs) {
            case GlyphSet::Xbox360: return DeviceKind::Xbox360;
            case GlyphSet::XboxOne:
            case GlyphSet::XboxSeries: return DeviceKind::XboxOne;
            case GlyphSet::PlayStation3: return DeviceKind::Ps3;
            case GlyphSet::PlayStation4: return DeviceKind::Ps4;
            case GlyphSet::PlayStation5: return DeviceKind::Ps5;
            case GlyphSet::SwitchPro: return DeviceKind::SwitchPro;
            case GlyphSet::JoyCon: return DeviceKind::JoyConPair;
            case GlyphSet::GameCube: return DeviceKind::GameCube;
            case GlyphSet::SteamController:
            case GlyphSet::SteamDeck: return DeviceKind::Steam;
            default: return DeviceKind::Standard;
        }
    }

    FaceLayout layout_of(GlyphSet glyphs) noexcept {
        switch (glyphs) {
            case GlyphSet::PlayStation3:
            case GlyphSet::PlayStation4:
            case GlyphSet::PlayStation5: return FaceLayout::PlayStation;
            case GlyphSet::SwitchPro:
            case GlyphSet::JoyCon:
            case GlyphSet::GameCube: return FaceLayout::Nintendo;
            default: return FaceLayout::Xbox;
        }
    }

    std::string glyph_id(GlyphSet glyphs, Button button) {
        return std::string{glyph_set_name(glyphs)} + "/" + slug(button_name(glyph_set_kind(glyphs), button));
    }

    std::string glyph_id(GlyphSet glyphs, Axis axis) {
        return std::string{glyph_set_name(glyphs)} + "/" + slug(axis_name(glyph_set_kind(glyphs), axis));
    }

    Identity identify(u16 vendor, u16 product, std::string_view raw_name, DeviceKind kind) noexcept {
        try {
            Identity out;
            out.vendor = vendor;
            out.product = product;
            const Brand vendor_brand = brand_of_vendor(vendor);
            const std::string name = lower(raw_name);

            const auto finish = [&](GlyphSet glyphs, Confidence confidence, std::string reason, const char *model = "") {
                out.glyphs = glyphs;
                out.confidence = confidence;
                out.reason = std::move(reason);
                out.model = model;
                out.layout = layout_of(glyphs);
                out.family = family_of(glyph_set_kind(glyphs));
                if (glyphs == GlyphSet::Generic) {
                    out.family = Family::Generic;
                }
                // The brand is the vendor's when it has one; a pad whose glyphs belong to another brand is an imitation of it.
                const Brand glyph_brand = brand_of_glyphs(glyphs);
                out.brand = vendor_brand != Brand::Unknown ? vendor_brand : glyph_brand;
                out.emulates = glyph_brand != Brand::Unknown && vendor_brand != Brand::Unknown && vendor_brand != Brand::Other && vendor_brand != glyph_brand;
                out.brand_name = std::string{brand_name(out.brand)};
                return out;
            };

            // 1. A known model: the vendor and product ids.
            for (const ProductRow &row : kProducts) {
                if (row.vendor == vendor && row.product == product) {
                    return finish(row.glyphs, Confidence::Exact, std::format("product id {:04x}:{:04x} is a {}", vendor, product, row.model), row.model);
                }
            }

            // 2. The driver's own idea of the pad (SDL knows many more models than this table), then the name.
            bool kind_known = false;
            GlyphSet from_kind = glyphs_of_kind(kind, kind_known);
            const bool series = has(name, "series") || has(name, "elite series") || has(name, "xbox wireless");
            GlyphSet from_name = GlyphSet::Generic;
            bool name_known = true;
            const char *name_model = "";
            if (has(name, "dualsense")) {
                from_name = GlyphSet::PlayStation5;
                name_model = "DualSense";
            } else if (has(name, "dualshock 4") || has(name, "ds4") || (has(name, "wireless controller") && vendor == 0x054c)) {
                from_name = GlyphSet::PlayStation4;
                name_model = "DualShock 4";
            } else if (has(name, "dualshock 3") || has(name, "sixaxis") || has(name, "playstation(r)3") || has(name, "playstation 3")) {
                from_name = GlyphSet::PlayStation3;
                name_model = "DualShock 3";
            } else if (has(name, "xbox 360") || has(name, "x360")) {
                from_name = GlyphSet::Xbox360;
                name_model = "Xbox 360 controller";
            } else if (has(name, "xbox")) {
                from_name = series ? GlyphSet::XboxSeries : GlyphSet::XboxOne;
                name_model = series ? "Xbox Series controller" : "Xbox One controller";
            } else if (has(name, "pro controller") || has(name, "switch pro")) {
                from_name = GlyphSet::SwitchPro;
                name_model = "Switch Pro Controller";
            } else if (has(name, "joy-con") || has(name, "joycon")) {
                from_name = GlyphSet::JoyCon;
                name_model = "Joy-Con";
            } else if (has(name, "gamecube")) {
                from_name = GlyphSet::GameCube;
                name_model = "GameCube controller";
            } else if (has(name, "steam deck")) {
                from_name = GlyphSet::SteamDeck;
                name_model = "Steam Deck";
            } else if (has(name, "steam controller") || has(name, "steam virtual")) {
                from_name = GlyphSet::SteamController;
                name_model = "Steam Controller";
            } else if (has(name, "stadia")) {
                from_name = GlyphSet::Stadia;
                name_model = "Stadia controller";
            } else if (has(name, "luna")) {
                from_name = GlyphSet::Luna;
                name_model = "Luna controller";
            } else {
                name_known = false;
            }

            // The driver's kind wins when it is specific (it looked at more than the name); the name refines the generation within a brand.
            if (kind_known) {
                GlyphSet chosen = from_kind;
                if (name_known && brand_of_glyphs(from_name) == brand_of_glyphs(from_kind)) {
                    // "Xbox Series" in the name upgrades an Xbox One kind, and so on.
                    chosen = from_name;
                }
                return finish(chosen, Confidence::Name, std::format("the driver reported a {} pad{}", glyph_set_name(from_kind), name_known && chosen == from_name ? " (name agrees)" : ""),
                              name_known && chosen == from_name ? name_model : "");
            }
            if (name_known) {
                return finish(from_name, Confidence::Name, std::format("the name '{}' says {}", std::string{raw_name}, glyph_set_name(from_name)), name_model);
            }

            // 3. Only the vendor. Newest generation of the brand.
            switch (vendor_brand) {
                case Brand::Sony: return finish(GlyphSet::PlayStation5, Confidence::Vendor, std::format("vendor id {:04x} is Sony", vendor));
                case Brand::Microsoft: return finish(GlyphSet::XboxSeries, Confidence::Vendor, std::format("vendor id {:04x} is Microsoft", vendor));
                case Brand::Nintendo: return finish(GlyphSet::SwitchPro, Confidence::Vendor, std::format("vendor id {:04x} is Nintendo", vendor));
                case Brand::Valve: return finish(GlyphSet::SteamDeck, Confidence::Vendor, std::format("vendor id {:04x} is Valve", vendor));
                case Brand::Google: return finish(GlyphSet::Stadia, Confidence::Vendor, std::format("vendor id {:04x} is Google", vendor));
                case Brand::Amazon: return finish(GlyphSet::Luna, Confidence::Vendor, std::format("vendor id {:04x} is Amazon", vendor));
                default: break;
            }

            // 4. Third-party makers whose pads present as an Xbox pad (Logitech, Razer, PowerA, Hori, PDP, 8BitDo in X-input mode, ...), or
            //    nothing at all: the Xbox layout, which is what they are overwhelmingly like.
            return finish(GlyphSet::Generic, vendor_brand != Brand::Unknown ? Confidence::Vendor : Confidence::Guess,
                          vendor_brand != Brand::Unknown ? std::format("vendor id {:04x} is {}, whose pads use the Xbox layout", vendor, brand_name(vendor_brand))
                                                         : std::string{"nothing identifies this pad: using the Xbox layout"});
        } catch (...) {
            return Identity{};
        }
    }

    Identity identify(u32 id) noexcept {
        const auto devices = list();
        if (!devices) {
            return Identity{};
        }
        for (const Info &info : *devices) {
            if (info.id == id) {
                return identify(info.vendor, info.product, info.name, info.kind);
            }
        }
        return Identity{};
    }

} // namespace SFT::WindowManager::Gamepads
