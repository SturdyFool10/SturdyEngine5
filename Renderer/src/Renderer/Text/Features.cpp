#include <Renderer/Text/Features.hpp>

#include <algorithm>
#include <cstdio>
#include <format>
#include <initializer_list>
#include <iterator>

#include <Renderer/Text/FontDatabase.hpp>

using std::string_view;

namespace SFT::Text {

/// Returns a human-readable name for the supplied feature value.
///
/// @param tag `tag` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
UString feature_name(u32 tag) {
    struct Entry {
        u32 tag;
        const char *name;
    };
    static constexpr array<Entry, 33> table{{
        {feature_tag("aalt"), "Access All Alternates"},
        {feature_tag("calt"), "Contextual Alternates"},
        {feature_tag("case"), "Case-Sensitive Forms"},
        {feature_tag("ccmp"), "Glyph Composition/Decomposition"},
        {feature_tag("clig"), "Contextual Ligatures"},
        {feature_tag("cpsp"), "Capital Spacing"},
        {feature_tag("curs"), "Cursive Positioning"},
        {feature_tag("dlig"), "Discretionary Ligatures"},
        {feature_tag("dnom"), "Denominators"},
        {feature_tag("frac"), "Fractions"},
        {feature_tag("kern"), "Kerning"},
        {feature_tag("liga"), "Standard Ligatures"},
        {feature_tag("lnum"), "Lining Figures"},
        {feature_tag("locl"), "Localized Forms"},
        {feature_tag("mark"), "Mark Positioning"},
        {feature_tag("mkmk"), "Mark-to-Mark Positioning"},
        {feature_tag("numr"), "Numerators"},
        {feature_tag("onum"), "Oldstyle Figures"},
        {feature_tag("ordn"), "Ordinals"},
        {feature_tag("pnum"), "Proportional Figures"},
        {feature_tag("rclt"), "Required Contextual Alternates"},
        {feature_tag("rlig"), "Required Ligatures"},
        {feature_tag("salt"), "Stylistic Alternates"},
        {feature_tag("sinf"), "Scientific Inferiors"},
        {feature_tag("smcp"), "Small Capitals"},
        {feature_tag("c2sc"), "Small Capitals From Capitals"},
        {feature_tag("subs"), "Subscript"},
        {feature_tag("sups"), "Superscript"},
        {feature_tag("swsh"), "Swash"},
        {feature_tag("titl"), "Titling"},
        {feature_tag("tnum"), "Tabular Figures"},
        {feature_tag("zero"), "Slashed Zero"},
        {feature_tag("rvrn"), "Required Variation Alternates"},
    }};
    for (const Entry &entry : table) {
        if (entry.tag == tag) {
            return UString{entry.name};
        }
    }
    const char first = static_cast<char>((tag >> 24u) & 0xFFu);
    const char second = static_cast<char>((tag >> 16u) & 0xFFu);
    const char third = static_cast<char>((tag >> 8u) & 0xFFu);
    const char fourth = static_cast<char>(tag & 0xFFu);
    if ((first == 's' && second == 's') || (first == 'c' && second == 'v')) {
        if (third >= '0' && third <= '9' && fourth >= '0' && fourth <= '9') {
            const unsigned int index = static_cast<unsigned int>(third - '0') * 10u +
                                       static_cast<unsigned int>(fourth - '0');
            return std::format("{} {}", first == 's' ? "Stylistic Set" : "Character Variant", index);
        }
    }
    return {};
}

namespace {

/// Sets the feature for this `Text`.
///
/// @param settings Configuration values controlling the operation.
/// @param setting `setting` value used by the operation.
///
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
void set_feature(vector<OpenTypeFeatureSetting> &settings, OpenTypeFeatureSetting setting) {
    auto existing = std::ranges::find_if(settings, [&](const OpenTypeFeatureSetting &candidate) {
        return candidate.tag == setting.tag && candidate.start == setting.start && candidate.end == setting.end;
    });
    if (existing == settings.end()) {
        settings.push_back(setting);
    } else {
        *existing = setting;
    }
}

/// Sets the typed feature for this `Text`.
///
/// @param settings Configuration values controlling the operation.
/// @param value Value consumed by the operation.
void set_typed_feature(vector<OpenTypeFeatureSetting> &settings, const char tag[5], const optional<u32> &value) {
    if (value) {
        set_feature(settings, OpenTypeFeatureSetting{.tag = feature_tag(tag), .value = *value});
    }
}

/// Performs the trim ascii whitespace operation for `Text` using the supplied arguments.
///
/// @param token `token` value used by the operation.
///
/// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
/// @note This function does not throw exceptions.
[[nodiscard]] string_view trim_ascii_whitespace(string_view token) noexcept {
    constexpr string_view whitespace = " \t\r\n\f\v";
    const usize first = token.find_first_not_of(whitespace);
    if (first == string_view::npos) {
        return {};
    }
    const usize last = token.find_last_not_of(whitespace);
    return token.substr(first, last - first + 1);
}

} // namespace

/// Performs the feature settings operation for `Text` using the supplied arguments.
///
/// @param features `features` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
vector<OpenTypeFeatureSetting> feature_settings(const OpenTypeFeatureOptions &features) {
    vector<OpenTypeFeatureSetting> settings;
    settings.reserve(32 + features.custom.size());

    set_typed_feature(settings, "aalt", features.aalt);
    set_typed_feature(settings, "calt", features.calt);
    set_typed_feature(settings, "case", features.case_);
    set_typed_feature(settings, "ccmp", features.ccmp);
    set_typed_feature(settings, "clig", features.clig);
    set_typed_feature(settings, "cpsp", features.cpsp);
    set_typed_feature(settings, "curs", features.curs);
    set_typed_feature(settings, "dlig", features.dlig);
    set_typed_feature(settings, "dnom", features.dnom);
    set_typed_feature(settings, "frac", features.frac);
    set_typed_feature(settings, "kern", features.kern);
    set_typed_feature(settings, "liga", features.liga);
    set_typed_feature(settings, "lnum", features.lnum);
    set_typed_feature(settings, "locl", features.locl);
    set_typed_feature(settings, "mark", features.mark);
    set_typed_feature(settings, "mkmk", features.mkmk);
    set_typed_feature(settings, "numr", features.numr);
    set_typed_feature(settings, "onum", features.onum);
    set_typed_feature(settings, "ordn", features.ordn);
    set_typed_feature(settings, "pnum", features.pnum);
    set_typed_feature(settings, "rclt", features.rclt);
    set_typed_feature(settings, "rlig", features.rlig);
    set_typed_feature(settings, "salt", features.salt);
    set_typed_feature(settings, "sinf", features.sinf);
    set_typed_feature(settings, "smcp", features.smcp);
    set_typed_feature(settings, "c2sc", features.c2sc);
    set_typed_feature(settings, "subs", features.subs);
    set_typed_feature(settings, "sups", features.sups);
    set_typed_feature(settings, "swsh", features.swsh);
    set_typed_feature(settings, "titl", features.titl);
    set_typed_feature(settings, "tnum", features.tnum);
    set_typed_feature(settings, "zero", features.zero);

    for (const OpenTypeFeatureSetting &custom : features.custom) {
        set_feature(settings, custom);
    }
    return settings;
}

/// Parses feature settings into structured state.
///
/// @param specification `specification` value used by the operation.
///
/// @return Returns the value alternative on success; the error alternative describes why the operation failed.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `TextErrorCode::InvalidArgument`.
TextExpected<vector<OpenTypeFeatureSetting>> parse_feature_settings(const ustr &specification) {
    vector<OpenTypeFeatureSetting> settings;
    const string_view text = specification.cpp_string_view();
    if (text.empty()) {
        return settings;
    }

    usize offset = 0;
    while (offset <= text.size()) {
        const usize comma = text.find(',', offset);
        const usize end = comma == string_view::npos ? text.size() : comma;
        const string_view token = trim_ascii_whitespace(text.substr(offset, end - offset));
        if (token.empty()) {
            return text_error(TextErrorCode::InvalidArgument,
                              std::format("OpenType feature list contains an empty entry at byte {}.", offset));
        }

        hb_feature_t feature{};
        if (!hb_feature_from_string(token.data(), static_cast<int>(token.size()), &feature)) {
            return text_error(TextErrorCode::InvalidArgument,
                              std::format("Invalid OpenType feature expression '{}'.", token));
        }
        set_feature(settings, OpenTypeFeatureSetting{
                                  .tag = feature.tag,
                                  .value = feature.value,
                                  .start = feature.start,
                                  .end = feature.end,
                              });

        if (comma == string_view::npos) {
            break;
        }
        offset = comma + 1;
    }
    return settings;
}

} // namespace SFT::Text

namespace SFT::Text::Detail {

/// Performs the table feature tags operation for `Detail` using the supplied arguments.
///
/// @param face `face` value used by the operation.
/// @param table_tag `table_tag` value used by the operation.
/// @param script `script` value used by the operation.
/// @param language `language` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
vector<u32> table_feature_tags(hb_face_t *face, hb_tag_t table_tag, const ustr &script,
                               const ustr &language) {
    unsigned int script_index = HB_OT_LAYOUT_NO_SCRIPT_INDEX;
    unsigned int language_index = HB_OT_LAYOUT_DEFAULT_LANGUAGE_INDEX;
    bool have_script = false;

    if (!script.empty()) {
        const hb_script_t hb_script =
            hb_script_from_string(script.data(), static_cast<int>(script.byte_size()));
        const hb_language_t hb_language =
            language.empty() ? HB_LANGUAGE_INVALID
                             : hb_language_from_string(language.data(), static_cast<int>(language.byte_size()));

        array<hb_tag_t, HB_OT_MAX_TAGS_PER_SCRIPT> script_tags{};
        array<hb_tag_t, HB_OT_MAX_TAGS_PER_LANGUAGE> language_tags{};
        unsigned int script_count = static_cast<unsigned int>(script_tags.size());
        unsigned int language_count = static_cast<unsigned int>(language_tags.size());
        hb_ot_tags_from_script_and_language(hb_script, hb_language, &script_count, script_tags.data(),
                                            &language_count, language_tags.data());

        for (unsigned int i = 0; i < script_count && !have_script; ++i) {
            if (hb_ot_layout_table_find_script(face, table_tag, script_tags[i], &script_index)) {
                have_script = true;
                if (language_count > 0) {
                    hb_ot_layout_script_select_language(face, table_tag, script_index, language_count,
                                                        language_tags.data(), &language_index);
                }
            }
        }
    }

    unsigned int probe = 0;
    const unsigned int total =
        have_script ? hb_ot_layout_language_get_feature_tags(face, table_tag, script_index, language_index,
                                                              0, &probe, nullptr)
                    : hb_ot_layout_table_get_feature_tags(face, table_tag, 0, &probe, nullptr);
    if (total == 0) {
        return {};
    }
    vector<hb_tag_t> tags(total);
    unsigned int written = total;
    if (have_script) {
        hb_ot_layout_language_get_feature_tags(face, table_tag, script_index, language_index, 0, &written,
                                               tags.data());
    } else {
        hb_ot_layout_table_get_feature_tags(face, table_tag, 0, &written, tags.data());
    }
    tags.resize(written);
    return vector<u32>(tags.begin(), tags.end());
}

} // namespace SFT::Text::Detail

namespace SFT::Text {

/// Performs the available features operation for `Text` using the supplied arguments.
///
/// @param font `font` value used by the operation.
/// @param script `script` value used by the operation.
/// @param language `language` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
vector<OpenTypeFeature> available_features(const Font &font, const ustr &script, const ustr &language) {
    vector<OpenTypeFeature> features;
    if (!font) {
        return features;
    }
    hb_face_t *face = font.face_handle();

    for (hb_tag_t table_tag : {HB_OT_TAG_GSUB, HB_OT_TAG_GPOS}) {
        for (u32 tag : Detail::table_feature_tags(face, table_tag, script, language)) {
            auto existing = std::ranges::find_if(features, [tag](const OpenTypeFeature &listed) { return listed.tag == tag; });
            if (existing == features.end()) {
                features.push_back(OpenTypeFeature{.tag = tag, .name = feature_name(tag)});
                existing = std::prev(features.end());
            }
            (table_tag == HB_OT_TAG_GSUB ? existing->in_gsub : existing->in_gpos) = true;

            // The font's own label and parameter count for the feature (stylistic sets and character variants usually have them).
            if (existing->label.empty() && existing->variants == 0) {
                // The font's feature list is indexed; the first entry with this tag carries the name ids.
                unsigned int index = 0;
                bool found = false;
                unsigned int probe = 0;
                const unsigned int total = hb_ot_layout_table_get_feature_tags(face, table_tag, 0, &probe, nullptr);
                vector<hb_tag_t> all_tags(total);
                unsigned int written = total;
                hb_ot_layout_table_get_feature_tags(face, table_tag, 0, &written, all_tags.data());
                for (unsigned int i = 0; i < written && !found; ++i) {
                    if (all_tags[i] == tag) {
                        index = i;
                        found = true;
                    }
                }
                if (found) {
                    hb_ot_name_id_t label_id = HB_OT_NAME_ID_INVALID;
                    hb_ot_name_id_t tooltip_id = HB_OT_NAME_ID_INVALID;
                    hb_ot_name_id_t sample_id = HB_OT_NAME_ID_INVALID;
                    hb_ot_name_id_t first_parameter_id = HB_OT_NAME_ID_INVALID;
                    unsigned int named_parameters = 0;
                    if (hb_ot_layout_feature_get_name_ids(face, table_tag, index, &label_id, &tooltip_id, &sample_id, &named_parameters,
                                                          &first_parameter_id)) {
                        if (label_id != HB_OT_NAME_ID_INVALID) {
                            existing->label = Detail::read_name(face, label_id);
                        }
                        existing->variants = named_parameters;
                    }
                }
            }
        }
    }
    return features;
}

string feature_tag_string(u32 tag) {
    char code[5] = {static_cast<char>((tag >> 24) & 0xFF), static_cast<char>((tag >> 16) & 0xFF), static_cast<char>((tag >> 8) & 0xFF),
                    static_cast<char>(tag & 0xFF), '\0'};
    return string{code, 4};
}

vector<string> font_scripts(const Font &font) {
    vector<string> scripts;
    if (!font) {
        return scripts;
    }
    for (hb_tag_t table_tag : {HB_OT_TAG_GSUB, HB_OT_TAG_GPOS}) {
        unsigned int probe = 0;
        // With no output array the return value is the number of scripts.
        const unsigned int count = hb_ot_layout_table_get_script_tags(font.face_handle(), table_tag, 0, &probe, nullptr);
        vector<hb_tag_t> tags(count);
        unsigned int written = count;
        hb_ot_layout_table_get_script_tags(font.face_handle(), table_tag, 0, &written, tags.data());
        tags.resize(written);
        for (const hb_tag_t tag : tags) {
            string code = feature_tag_string(tag);
            if (std::ranges::find(scripts, code) == scripts.end()) {
                scripts.push_back(std::move(code));
            }
        }
    }
    return scripts;
}

bool font_has_feature(const Font &font, u32 tag, const ustr &script, const ustr &language) {
    if (!font) {
        return false;
    }
    for (const hb_tag_t table_tag : {HB_OT_TAG_GSUB, HB_OT_TAG_GPOS}) {
        const vector<u32> tags = Detail::table_feature_tags(font.face_handle(), table_tag, script, language);
        if (std::ranges::find(tags, tag) != tags.end()) {
            return true;
        }
    }
    return false;
}

vector<string> variant_features(const FontVariants &v) {
    vector<string> out;
    const auto flag = [&out](const optional<bool> &value, std::initializer_list<const char *> tags) {
        if (value) {
            for (const char *tag : tags) {
                out.push_back(*value ? string{tag} : "-" + string{tag});
            }
        }
    };
    const auto numbered = [](const char *prefix, u32 number) {
        char digits[8];
        std::snprintf(digits, sizeof(digits), "%02u", number % 100);
        return string{prefix} + digits;
    };

    flag(v.common_ligatures, {"liga", "clig"});
    flag(v.discretionary_ligatures, {"dlig"});
    flag(v.historical_ligatures, {"hlig"});
    flag(v.contextual_alternates, {"calt"});
    flag(v.kerning, {"kern"});
    switch (v.caps) {
    case CapsVariant::Normal: break;
    case CapsVariant::SmallCaps: out.push_back("smcp"); break;
    case CapsVariant::AllSmallCaps: out.insert(out.end(), {"smcp", "c2sc"}); break;
    case CapsVariant::PetiteCaps: out.push_back("pcap"); break;
    case CapsVariant::AllPetiteCaps: out.insert(out.end(), {"pcap", "c2pc"}); break;
    case CapsVariant::Unicase: out.push_back("unic"); break;
    case CapsVariant::TitlingCaps: out.push_back("titl"); break;
    }
    if (v.figure == NumericFigure::Lining) out.push_back("lnum");
    if (v.figure == NumericFigure::Oldstyle) out.push_back("onum");
    if (v.spacing == NumericSpacing::Proportional) out.push_back("pnum");
    if (v.spacing == NumericSpacing::Tabular) out.push_back("tnum");
    if (v.fraction == NumericFraction::Diagonal) out.push_back("frac");
    if (v.fraction == NumericFraction::Stacked) out.push_back("afrc");
    if (v.ordinal) out.push_back("ordn");
    if (v.slashed_zero) out.push_back("zero");
    if (v.position == VariantPosition::Subscript) out.push_back("subs");
    if (v.position == VariantPosition::Superscript) out.push_back("sups");
    switch (v.east_asian) {
    case EastAsianForm::Default: break;
    case EastAsianForm::Jis78: out.push_back("jp78"); break;
    case EastAsianForm::Jis83: out.push_back("jp83"); break;
    case EastAsianForm::Jis90: out.push_back("jp90"); break;
    case EastAsianForm::Jis04: out.push_back("jp04"); break;
    case EastAsianForm::Simplified: out.push_back("smpl"); break;
    case EastAsianForm::Traditional: out.push_back("trad"); break;
    }
    if (v.full_width) out.push_back("fwid");
    if (v.proportional_width) out.push_back("pwid");
    if (v.ruby) out.push_back("ruby");
    if (v.historical_forms) out.push_back("hist");
    for (const u8 set : v.stylistic_sets) {
        if (set >= 1 && set <= 20) {
            out.push_back(numbered("ss", set));
        }
    }
    for (const auto &[number, alternate] : v.character_variants) {
        if (number >= 1 && number <= 99) {
            out.push_back(numbered("cv", number) + "=" + std::to_string(alternate));
        }
    }
    if (v.swash != 0) out.push_back("swsh=" + std::to_string(v.swash));
    if (v.ornaments != 0) out.push_back("ornm=" + std::to_string(v.ornaments));
    if (v.annotation != 0) out.push_back("nalt=" + std::to_string(v.annotation));
    return out;
}

vector<FontAxis> font_axes(const Font &font) {
    vector<FontAxis> out;
    if (!font) {
        return out;
    }
    hb_face_t *face = font.face_handle();
    const unsigned int count = hb_ot_var_get_axis_count(face);
    vector<hb_ot_var_axis_info_t> infos(count);
    unsigned int returned = count;
    hb_ot_var_get_axis_infos(face, 0, &returned, infos.data());
    for (unsigned int i = 0; i < returned; ++i) {
        FontAxis axis;
        axis.tag = feature_tag_string(infos[i].tag);
        axis.name = Detail::read_name(face, infos[i].name_id);
        axis.min_value = infos[i].min_value;
        axis.default_value = infos[i].default_value;
        axis.max_value = infos[i].max_value;
        axis.registered = axis.tag == "wght" || axis.tag == "wdth" || axis.tag == "slnt" || axis.tag == "ital" || axis.tag == "opsz";
        out.push_back(std::move(axis));
    }
    return out;
}

string join_feature_specifications(const vector<string> &specifications) {
    string joined;
    for (const string &specification : specifications) {
        if (!joined.empty()) {
            joined += ',';
        }
        joined += specification;
    }
    return joined;
}

/// Disables ligatures using the supplied arguments and current state.
///
/// @return Returns the current disable ligatures value.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
OpenTypeFeatureOptions disable_ligatures() {
    OpenTypeFeatureOptions features;
    features.clig = 0;
    features.dlig = 0;
    features.liga = 0;
    return features;
}

/// Enables small caps using the supplied arguments and current state.
///
/// @return Returns the current enable small caps value.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
OpenTypeFeatureOptions enable_small_caps() {
    OpenTypeFeatureOptions features;
    features.smcp = 1;
    features.c2sc = 1;
    return features;
}

} // namespace SFT::Text
