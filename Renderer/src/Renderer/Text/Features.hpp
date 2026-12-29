#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <array>
#include <hb.h>
#include <hb-ot.h>
#include <optional>
#include <vector>
#pragma endregion

#include <Renderer/Text/Error.hpp>
#include <Renderer/Text/Font.hpp>

using std::array;
using std::optional;
using std::vector;

namespace SFT::Text {


    struct OpenTypeFeatureSetting {
        u32 tag = 0;
        u32 value = 1;
        u32 start = HB_FEATURE_GLOBAL_START;
        u32 end = HB_FEATURE_GLOBAL_END;
    };


    struct OpenTypeFeatureOptions {
        optional<u32> aalt;
        optional<u32> calt;
        optional<u32> case_;
        optional<u32> ccmp;
        optional<u32> clig;
        optional<u32> cpsp;
        optional<u32> curs;
        optional<u32> dlig;
        optional<u32> dnom;
        optional<u32> frac;
        optional<u32> kern;
        optional<u32> liga;
        optional<u32> lnum;
        optional<u32> locl;
        optional<u32> mark;
        optional<u32> mkmk;
        optional<u32> numr;
        optional<u32> onum;
        optional<u32> ordn;
        optional<u32> pnum;
        optional<u32> rclt;
        optional<u32> rlig;
        optional<u32> salt;
        optional<u32> sinf;
        optional<u32> smcp;
        optional<u32> c2sc;
        optional<u32> subs;
        optional<u32> sups;
        optional<u32> swsh;
        optional<u32> titl;
        optional<u32> tnum;
        optional<u32> zero;
        vector<OpenTypeFeatureSetting> custom;
    };


    struct OpenTypeFeature {
        u32 tag = 0;
        /// What the engine knows the registered feature as ("Standard Ligatures"); empty for a tag it has no description of.
        UString name;
        /// The label the font itself gives the feature (its name table's feature UI label, e.g. "Slashed zero" for `zero` or a stylistic set's
        /// name for `ss01`); empty when the font does not name it.
        UString label;
        /// The feature is defined in the font's substitution (`GSUB`) and/or positioning (`GPOS`) table.
        bool in_gsub = false;
        bool in_gpos = false;
        /// For a character variant (`cv01`..`cv99`): how many alternates the font offers, so a value of `1..variants` selects one. 0 otherwise.
        u32 variants = 0;
    };

    /// CSS `font-variant-*` expressed over OpenType features, for the common cases: what HTML's `<font>`/`font-variant` can ask for. Anything
    /// not covered here (including tags only one font defines) goes through the raw feature list (`StackRequest::features`).
    enum class CapsVariant : u8 { Normal, SmallCaps, AllSmallCaps, PetiteCaps, AllPetiteCaps, Unicase, TitlingCaps };
    enum class NumericFigure : u8 { Default, Lining, Oldstyle };
    enum class NumericSpacing : u8 { Default, Proportional, Tabular };
    enum class NumericFraction : u8 { Default, Diagonal, Stacked };
    enum class VariantPosition : u8 { Normal, Subscript, Superscript };
    enum class EastAsianForm : u8 { Default, Jis78, Jis83, Jis90, Jis04, Simplified, Traditional };

    struct FontVariants {
        CapsVariant caps = CapsVariant::Normal;
        NumericFigure figure = NumericFigure::Default;
        NumericSpacing spacing = NumericSpacing::Default;
        NumericFraction fraction = NumericFraction::Default;
        bool ordinal = false;
        bool slashed_zero = false;
        /// `nullopt` leaves the font's default; `true` forces on, `false` forces off.
        optional<bool> common_ligatures;
        optional<bool> discretionary_ligatures;
        optional<bool> historical_ligatures;
        optional<bool> contextual_alternates;
        optional<bool> kerning;
        VariantPosition position = VariantPosition::Normal;
        EastAsianForm east_asian = EastAsianForm::Default;
        bool full_width = false;
        bool proportional_width = false;
        bool ruby = false;
        bool historical_forms = false;
        /// Stylistic sets 1..20 (`ss01`..`ss20`) to switch on.
        vector<u8> stylistic_sets;
        /// Character variants: (number 1..99, alternate) -> `cvNN=alternate`.
        vector<std::pair<u8, u32>> character_variants;
        /// `swsh`, `ornm` and `nalt` with the given alternate (0 = not requested).
        u32 swash = 0;
        u32 ornaments = 0;
        u32 annotation = 0;
    };

    /// The feature specifications (`smcp`, `-liga`, `ss03`, `cv05=2`, ...) `variants` stands for, in an order where later ones win.
    [[nodiscard]] vector<string> variant_features(const FontVariants &variants);

    /// One variation axis of a variable font, including custom axes (any four-character tag a designer made up).
    struct FontAxis {
        string tag;
        /// The name the font gives the axis ("Weight", "Grade"); empty when it has none.
        UString name;
        f32 min_value = 0.0f;
        f32 default_value = 0.0f;
        f32 max_value = 0.0f;
        /// True for the registered axes (`wght`, `wdth`, `slnt`, `ital`, `opsz`); lower-case tags are registered, upper-case are custom.
        bool registered = false;
    };

    [[nodiscard]] vector<FontAxis> font_axes(const Font &font);

    /// The four characters of `tag` ("liga").
    [[nodiscard]] string feature_tag_string(u32 tag);

    /// The script tags (ISO 15924 style, "Latn", "Arab", "Hani") the font's layout tables define features for.
    [[nodiscard]] vector<string> font_scripts(const Font &font);

    /// Whether the font defines `tag` for the script and language.
    [[nodiscard]] bool font_has_feature(const Font &font, u32 tag, const ustr &script = ustr{}, const ustr &language = ustr{});

    /// Joins feature specifications (`liga`, `-calt`, `ss01=2`, `+kern`) into the comma-separated form `parse_feature_settings` and the UI take.
    [[nodiscard]] string join_feature_specifications(const vector<string> &specifications);


    /// Performs the feature tag operation using the supplied arguments.
    ///
    /// @param code `code` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] constexpr u32 feature_tag(const char code[5]) noexcept {
        return HB_TAG(static_cast<unsigned char>(code[0]), static_cast<unsigned char>(code[1]),
                      static_cast<unsigned char>(code[2]), static_cast<unsigned char>(code[3]));
    }


    /// Returns a human-readable name for the supplied feature value.
    ///
    /// @param tag `tag` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] UString feature_name(u32 tag);


    /// Performs the feature settings operation using the supplied arguments.
    ///
    /// @param features `features` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<OpenTypeFeatureSetting> feature_settings(const OpenTypeFeatureOptions &features);


    /// Parses feature settings into structured state.
    ///
    /// @param specification `specification` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `TextErrorCode::InvalidArgument`.
    [[nodiscard]] TextExpected<vector<OpenTypeFeatureSetting>> parse_feature_settings(const ustr &specification);

    namespace Detail {


        /// Performs the table feature tags operation using the supplied arguments.
        ///
        /// @param face `face` value used by the operation.
        /// @param table_tag `table_tag` value used by the operation.
        /// @param script `script` value used by the operation.
        /// @param language `language` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] vector<u32> table_feature_tags(hb_face_t *face, hb_tag_t table_tag, const ustr &script,
                                                     const ustr &language);

    } // namespace Detail


    /// Performs the available features operation using the supplied arguments.
    ///
    /// @param font `font` value used by the operation.
    /// @param script `script` value used by the operation.
    /// @param language `language` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<OpenTypeFeature> available_features(const Font &font, const ustr &script = ustr{},
                                                              const ustr &language = ustr{});


    /// Disables ligatures using the supplied arguments and current state.
    ///
    /// @return Returns the current disable ligatures value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] OpenTypeFeatureOptions disable_ligatures();

    /// Enables small caps using the supplied arguments and current state.
    ///
    /// @return Returns the current enable small caps value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] OpenTypeFeatureOptions enable_small_caps();

} // namespace SFT::Text
