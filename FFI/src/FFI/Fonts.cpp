/// C ABI for the process-wide font manager (`SFT::Text::FontManager`): settings, role and group families, registering fonts, enumeration.
///
/// Every function forwards one call and needs no engine. The conversions from the C structs to `StackRequest` live here too (`to_stack_request`),
/// shared with the 3D text functions in Text3d.cpp.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <Renderer/Text/FontManager.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/FontRequest.hpp>

namespace SFT::Ffi {

    namespace {

        [[nodiscard]] std::vector<std::string> to_strings(const char *const *values, uint32_t count) {
            std::vector<std::string> out;
            for (uint32_t i = 0; values != nullptr && i < count; ++i) {
                if (values[i] != nullptr) {
                    out.emplace_back(values[i]);
                }
            }
            return out;
        }

        [[nodiscard]] std::string text_of(const char *value) { return value != nullptr ? std::string{value} : std::string{}; }

    } // namespace

    SturdyResult to_stack_request(const SturdyFontRequest *font, Text::StackRequest &out) {
        out = Text::StackRequest{};
        if (font == nullptr) {
            return STURDY_OK;
        }
        if (font->struct_size != sizeof(SturdyFontRequest)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyFontRequest::struct_size does not match this header");
        }
        if (font->role != nullptr && font->role[0] != '\0') {
            const std::optional<Text::FontRole> role = Text::font_role_from_name(font->role);
            if (!role) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, std::string{"unknown font role '"} + font->role + "'");
            }
            out.role = *role;
        }
        out.families = to_strings(font->families, font->family_count);
        out.weight = font->weight != 0 ? font->weight : u16{400};
        out.italic = font->italic != STURDY_FALSE;
        out.language = text_of(font->language);
        out.emoji = font->no_emoji == STURDY_FALSE;
        out.fallbacks = font->no_fallbacks == STURDY_FALSE;
        out.emoji_families = to_strings(font->emoji_families, font->emoji_family_count);
        out.fallback_families = to_strings(font->fallback_families, font->fallback_family_count);
        // `features` is a comma-separated list; each entry is validated when the stack is built, and a bad one is dropped with a warning.
        const std::string features = text_of(font->features);
        for (usize start = 0; start < features.size();) {
            usize end = features.find(',', start);
            if (end == std::string::npos) {
                end = features.size();
            }
            const std::string raw = features.substr(start, end - start);
            const usize first = raw.find_first_not_of(" \t");
            if (first != std::string::npos) {
                out.features.push_back(raw.substr(first, raw.find_last_not_of(" \t") + 1 - first));
            }
            start = end + 1;
        }
        return STURDY_OK;
    }

} // namespace SFT::Ffi

namespace {

    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    [[nodiscard]] SFT::Text::FontManager &manager() { return SFT::Text::FontManager::global(); }

    [[nodiscard]] std::vector<std::string> strings(const char *const *values, uint32_t count) {
        std::vector<std::string> out;
        for (uint32_t i = 0; values != nullptr && i < count; ++i) {
            if (values[i] != nullptr) {
                out.emplace_back(values[i]);
            }
        }
        return out;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_font_settings_init(SturdyFontSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings must not be null");
        }
        const SFT::Text::FontSettings defaults;
        *settings = SturdyFontSettings{};
        settings->struct_size = sizeof(SturdyFontSettings);
        settings->use_system_fonts = defaults.use_system_fonts ? STURDY_TRUE : STURDY_FALSE;
        settings->cjk_policy = static_cast<uint32_t>(defaults.cjk_policy);
        settings->emoji_policy = static_cast<uint32_t>(defaults.emoji_policy);
        settings->cjk_variant = -1;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_configure(const SturdyFontSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings must not be null");
        }
        if (settings->struct_size != sizeof(SturdyFontSettings)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyFontSettings::struct_size does not match this header");
        }
        SFT::Text::FontSettings out;
        const auto text = [](const char *value) { return value != nullptr ? SFT::UString{std::string{value}} : SFT::UString{}; };
        out.default_ui_font_family = text(settings->default_ui_font_family);
        out.default_world_font_family = text(settings->default_world_font_family);
        out.emoji_font_family = text(settings->emoji_font_family);
        out.extra_search_directories = strings(settings->extra_search_directories, settings->extra_search_directory_count);
        out.use_system_fonts = settings->use_system_fonts != STURDY_FALSE;
        if (settings->cjk_policy > static_cast<uint32_t>(SFT::Text::CjkPolicy::PreferSystem) ||
            settings->emoji_policy > static_cast<uint32_t>(SFT::Text::EmojiPolicy::PreferSystem) || settings->cjk_variant > 3) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "font policy or CJK variant out of range");
        }
        out.cjk_policy = static_cast<SFT::Text::CjkPolicy>(settings->cjk_policy);
        out.emoji_policy = static_cast<SFT::Text::EmojiPolicy>(settings->emoji_policy);
        if (settings->cjk_variant >= 0) {
            out.cjk_variant = static_cast<SFT::Text::CjkVariant>(settings->cjk_variant);
        }
        manager().configure(std::move(out));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_settings(SturdyFontSettings *out_settings) {
    return guarded([&]() -> SturdyResult {
        if (out_settings == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_settings must not be null");
        }
        if (out_settings->struct_size != sizeof(SturdyFontSettings)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyFontSettings::struct_size does not match this header");
        }
        const SFT::Text::FontSettings current = manager().settings();
        *out_settings = SturdyFontSettings{};
        out_settings->struct_size = sizeof(SturdyFontSettings);
        out_settings->use_system_fonts = current.use_system_fonts ? STURDY_TRUE : STURDY_FALSE;
        out_settings->cjk_policy = static_cast<uint32_t>(current.cjk_policy);
        out_settings->emoji_policy = static_cast<uint32_t>(current.emoji_policy);
        out_settings->cjk_variant = current.cjk_variant ? static_cast<int32_t>(*current.cjk_variant) : -1;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_request_init(SturdyFontRequest *request) {
    return guarded([&]() -> SturdyResult {
        if (request == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "request must not be null");
        }
        *request = SturdyFontRequest{};
        request->struct_size = sizeof(SturdyFontRequest);
        request->weight = 400;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_set_role_families(const char *role, const char *const *families, uint32_t count) {
    return guarded([&]() -> SturdyResult {
        const std::optional<SFT::Text::FontRole> parsed = role != nullptr ? SFT::Text::font_role_from_name(role) : std::nullopt;
        if (!parsed) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown font role");
        }
        manager().set_role_families(*parsed, strings(families, count));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_set_group_families(const char *group, const char *const *families, uint32_t count) {
    return guarded([&]() -> SturdyResult {
        const SFT::Text::GlyphGroup parsed = group != nullptr ? SFT::Text::glyph_group_from_name(group) : SFT::Text::GlyphGroup::Count;
        if (parsed == SFT::Text::GlyphGroup::Count) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown glyph group");
        }
        manager().set_group_families(parsed, strings(families, count));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_register_path(const char *path, uint32_t *out_added) {
    return guarded([&]() -> SturdyResult {
        if (path == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "path must not be null");
        }
        const SFT::usize added = manager().register_font_path(std::filesystem::path{path});
        if (out_added != nullptr) {
            *out_added = static_cast<uint32_t>(added);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_register_bytes(const void *data, uint64_t size, uint32_t *out_added) {
    return guarded([&]() -> SturdyResult {
        if (data == nullptr || size == 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "data must not be empty");
        }
        // The manager keeps the bytes for the life of the process, so the copy is deliberately never freed.
        auto *copy = new std::byte[size];
        std::memcpy(copy, data, size);
        const SFT::usize added = manager().register_font_bytes(std::span<const std::byte>{copy, static_cast<SFT::usize>(size)});
        if (out_added != nullptr) {
            *out_added = static_cast<uint32_t>(added);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_prewarm(void) {
    return guarded([&]() -> SturdyResult {
        manager().prewarm();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_family_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_count must not be null");
        }
        *out_count = static_cast<uint32_t>(manager().families().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_family_name(uint32_t index, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const std::vector<std::string> families = manager().families();
        if (index >= families.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "family index out of range");
        }
        SFT::usize length = 0;
        const SturdyResult result = copy_string_out(families[index], buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) {
            *out_length = length;
        }
        return result;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_resolve_role(const char *role, uint16_t weight, SturdyBool italic, SturdyBool *out_found, char *buffer,
                                                      uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const std::optional<SFT::Text::FontRole> parsed = role != nullptr ? SFT::Text::font_role_from_name(role) : std::nullopt;
        if (!parsed) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown font role");
        }
        SFT::Text::FontQuery query;
        query.weight = weight != 0 ? weight : SFT::u16{400};
        query.italic = italic != STURDY_FALSE;
        const std::optional<SFT::Text::FontFaceInfo> face = manager().resolve(*parsed, query);
        if (out_found != nullptr) {
            *out_found = face ? STURDY_TRUE : STURDY_FALSE;
        }
        SFT::usize length = 0;
        const SturdyResult result =
            copy_string_out(face ? face->family.cpp_string() : std::string{}, buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) {
            *out_length = length;
        }
        return result;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_font_cjk_variant(uint32_t *out_variant) {
    return guarded([&]() -> SturdyResult {
        if (out_variant == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_variant must not be null");
        }
        *out_variant = static_cast<uint32_t>(manager().cjk_variant());
        return STURDY_OK;
    });
}

} // extern "C"
