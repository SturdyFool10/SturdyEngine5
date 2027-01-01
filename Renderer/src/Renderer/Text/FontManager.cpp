#include <Renderer/Text/FontManager.hpp>

#pragma region Imports
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#pragma endregion

#include <Async/Async.hpp>
#include <Renderer/Text/EmbeddedFont.hpp>
#include <Renderer/Text/PlatformFonts.hpp>

namespace SFT::Text {

    std::string_view font_role_name(FontRole role) noexcept {
        switch (role) {
        case FontRole::Ui: return "ui";
        case FontRole::World: return "world";
        case FontRole::SystemUi: return "system-ui";
        case FontRole::Sans: return "sans-serif";
        case FontRole::Serif: return "serif";
        case FontRole::Mono: return "monospace";
        case FontRole::Emoji: return "emoji";
        case FontRole::Symbols: return "symbols";
        case FontRole::Math: return "math";
        case FontRole::Cjk: return "cjk";
        case FontRole::Count: break;
        }
        return "other";
    }

    std::optional<FontRole> font_role_from_name(std::string_view name) noexcept {
        string lowered;
        lowered.reserve(name.size());
        for (const char c : name) {
            lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        static constexpr std::pair<std::string_view, FontRole> names[] = {
            {"ui", FontRole::Ui},
            {"world", FontRole::World},
            {"system-ui", FontRole::SystemUi},
            {"ui-sans-serif", FontRole::SystemUi},
            {"sans-serif", FontRole::Sans},
            {"sans", FontRole::Sans},
            {"serif", FontRole::Serif},
            {"ui-serif", FontRole::Serif},
            {"monospace", FontRole::Mono},
            {"ui-monospace", FontRole::Mono},
            {"mono", FontRole::Mono},
            {"emoji", FontRole::Emoji},
            {"symbols", FontRole::Symbols},
            {"math", FontRole::Math},
            {"cjk", FontRole::Cjk},
        };
        for (const auto &[candidate, role] : names) {
            if (candidate == lowered) {
                return role;
            }
        }
        return std::nullopt;
    }

    void ResolvedFontStack::assemble(Entry primary, std::optional<Entry> emoji, vector<Entry> fallbacks, bool synthetic_bold,
                                     bool synthetic_italic) {
        static std::atomic<u64> next_serial{1};
        serial_ = next_serial.fetch_add(1);
        primary_ = std::move(primary);
        emoji_ = std::move(emoji);
        fallbacks_ = std::move(fallbacks);
        synthetic_bold_ = synthetic_bold;
        synthetic_italic_ = synthetic_italic;

        // Distinct ids so two runs in different fonts never compare equal when this stack is used on its own; the UI replaces them with its
        // generation-tagged cache ids.
        fallback_views_.clear();
        fallback_pointers_.clear();
        for (usize i = 0; i < fallbacks_.size(); ++i) {
            fallback_views_.push_back(FallbackFont{.font = fallbacks_[i].font.get(), .font_id = 3 + i, .is_color = false});
            fallback_pointers_.push_back(fallbacks_[i].font.get());
        }
        stack_ = FontStack{
            .primary = primary_.font.get(),
            .emoji = emoji_ ? emoji_->font.get() : nullptr,
            .primary_font_id = 1,
            .emoji_font_id = 2,
            .fallbacks = fallback_views_,
            .emoji_is_color = emoji_ ? emoji_->face.color : true,
        };
    }

    vector<OpenTypeFeature> ResolvedFontStack::available_features(const ustr &script, const ustr &language) const {
        return SFT::Text::available_features(*primary_.font, script, language);
    }

    vector<string> ResolvedFontStack::scripts() const { return font_scripts(*primary_.font); }

    string ResolvedFontStack::describe() const {
        const auto line = [](const char *label, const Entry &entry) {
            string text = string{label} + ": " + entry.face.family.cpp_string() + " " + entry.face.subfamily.cpp_string();
            text += entry.face.embedded.empty() ? " (" + entry.face.file_path + ")" : " (bundled)";
            return text;
        };
        string out = line("primary", primary_);
        if (synthetic_bold_ || synthetic_italic_) {
            out += string{" [synthetic"} + (synthetic_bold_ ? " bold" : "") + (synthetic_italic_ ? " italic" : "") + "]";
        }
        if (emoji_) {
            out += "\n" + line("emoji", *emoji_);
        }
        for (const Entry &fallback : fallbacks_) {
            out += "\n" + line("fallback", fallback);
        }
        return out;
    }

    namespace {

        constexpr usize role_count = static_cast<usize>(FontRole::Count);
        constexpr usize max_fallbacks = 12;
        constexpr int max_generic_depth = 4;

        struct Data {
            FontSettings settings;
            std::array<vector<string>, role_count> role_families;
            std::array<vector<string>, glyph_group_count> group_families;

            /// The bundled fonts and whatever the application registered; first in the catalog, so they win over a system copy of the same font.
            vector<FontFaceInfo> registered;
            bool bundled_loaded = false;
            std::optional<FontFaceInfo> bundled_ui;
            std::optional<FontFaceInfo> bundled_cjk;
            std::optional<FontFaceInfo> bundled_emoji;

            vector<FontFaceInfo> extra_faces;
            bool extra_scanned = false;
            vector<FontFaceInfo> application_faces;
            bool application_scanned = false;

            std::shared_ptr<const FontCatalog> merged;
            std::unordered_map<string, std::shared_ptr<const Font>> fonts;
            std::unordered_map<string, std::shared_ptr<const ResolvedFontStack>> stacks;
            std::unordered_set<string> reported_failures;
            /// The CJK form a stack request's `language` asks for, while that stack is being built.
            std::optional<CjkVariant> active_variant;
        };

        void invalidate(Data &data) {
            data.merged.reset();
            data.stacks.clear();
        }

        void ensure_bundled(Data &data) {
            if (data.bundled_loaded) {
                return;
            }
            data.bundled_loaded = true;
            const auto add = [&](std::span<const std::byte> bytes) -> std::optional<FontFaceInfo> {
                vector<FontFaceInfo> faces = read_font_memory(bytes);
                if (faces.empty()) {
                    return std::nullopt;
                }
                const auto best = std::ranges::min_element(faces, {}, [](const FontFaceInfo &face) { return style_distance(face, 400, false, 100); });
                std::optional<FontFaceInfo> chosen = *best;
                for (FontFaceInfo &face : faces) {
                    data.registered.push_back(std::move(face));
                }
                return chosen;
            };
            data.bundled_ui = add(embedded_default_font_bytes());
            data.bundled_cjk = add(embedded_default_cjk_font_bytes());
            data.bundled_emoji = add(embedded_default_emoji_font_bytes());
        }

        std::shared_ptr<const FontCatalog> catalog_of(Data &data) {
            if (data.merged) {
                return data.merged;
            }
            ensure_bundled(data);
            vector<FontFaceInfo> faces = data.registered;
            if (!data.extra_scanned) {
                data.extra_faces = scan_font_directories(data.settings.extra_search_directories);
                data.extra_scanned = true;
            }
            faces.insert(faces.end(), data.extra_faces.begin(), data.extra_faces.end());
            if (data.settings.use_system_fonts) {
                const std::span<const FontFaceInfo> system = FontCatalog::system().faces();
                faces.insert(faces.end(), system.begin(), system.end());
            } else {
                if (!data.application_scanned) {
                    const vector<string> directories = FontCatalog::application_font_directories();
                    data.application_faces = scan_font_directories(directories);
                    data.application_scanned = true;
                }
                faces.insert(faces.end(), data.application_faces.begin(), data.application_faces.end());
            }

            // The same font reached twice (the bundled Maple is also in the repository's Fonts directory) counts once, the earliest copy.
            std::unordered_set<string> seen;
            vector<FontFaceInfo> unique;
            unique.reserve(faces.size());
            for (FontFaceInfo &face : faces) {
                string identity = face.post_script_name.empty() ? face.key() : face.post_script_name;
                identity += "|" + std::to_string(face.weight) + (face.italic ? "i" : "n");
                if (seen.insert(std::move(identity)).second) {
                    unique.push_back(std::move(face));
                }
            }
            data.merged = std::make_shared<const FontCatalog>(std::move(unique));
            return data.merged;
        }

        bool covers(const FontFaceInfo &face, GlyphGroup group, f32 minimum) noexcept {
            return group == GlyphGroup::Count || (face.coverage != nullptr && face.coverage->fraction_of(group) >= minimum);
        }

        void append_platform(vector<string> &out, PlatformFontKind kind) {
            for (const char *name : platform_font_families(kind)) {
                out.emplace_back(name);
            }
        }

        CjkVariant variant_of(const Data &data) {
            if (data.active_variant) {
                return *data.active_variant;
            }
            return data.settings.cjk_variant.value_or(cjk_variant_for_locale(current_locale_tag()));
        }

        PlatformFontKind cjk_kind(CjkVariant variant) noexcept {
            switch (variant) {
            case CjkVariant::Traditional: return PlatformFontKind::CjkTraditional;
            case CjkVariant::Japanese: return PlatformFontKind::CjkJapanese;
            case CjkVariant::Korean: return PlatformFontKind::CjkKorean;
            case CjkVariant::Simplified: break;
            }
            return PlatformFontKind::CjkSimplified;
        }

        string family_of(const std::optional<FontFaceInfo> &face) { return face ? face->family.cpp_string() : string{}; }

        vector<string> cjk_chain(Data &data) {
            ensure_bundled(data);
            const CjkVariant variant = variant_of(data);
            vector<string> system;
            append_platform(system, cjk_kind(variant));
            const bool bundled_first = data.settings.cjk_policy == CjkPolicy::PreferEmbedded ||
                                       (data.settings.cjk_policy == CjkPolicy::Auto && variant == CjkVariant::Simplified);
            const string bundled = family_of(data.bundled_cjk);
            vector<string> chain;
            if (bundled_first && !bundled.empty()) {
                chain.push_back(bundled);
            }
            chain.insert(chain.end(), system.begin(), system.end());
            if (!bundled_first && !bundled.empty()) {
                chain.push_back(bundled);
            }
            return chain;
        }

        /// The default chain of family names for `role`, after the application's overrides.
        vector<string> role_chain(Data &data, FontRole role) {
            ensure_bundled(data);
            vector<string> chain = data.role_families[static_cast<usize>(role)];
            const string bundled = family_of(data.bundled_ui);
            const auto push = [&chain](const string &name) {
                if (!name.empty()) {
                    chain.push_back(name);
                }
            };
            const auto ui_default = [&] {
                push(data.settings.default_ui_font_family.cpp_string());
                push(bundled);
            };
            switch (role) {
            case FontRole::Ui: ui_default(); break;
            case FontRole::World:
                push(data.settings.default_world_font_family.cpp_string());
                ui_default();
                break;
            case FontRole::SystemUi:
                append_platform(chain, PlatformFontKind::SystemUi);
                append_platform(chain, PlatformFontKind::Sans);
                push(bundled);
                break;
            case FontRole::Sans:
                append_platform(chain, PlatformFontKind::Sans);
                append_platform(chain, PlatformFontKind::SystemUi);
                push(bundled);
                break;
            case FontRole::Serif:
                append_platform(chain, PlatformFontKind::Serif);
                push(bundled);
                break;
            case FontRole::Mono:
                // The bundled Maple is a monospace font, and the engine's: it comes first so code looks the same everywhere.
                push(bundled);
                append_platform(chain, PlatformFontKind::Mono);
                break;
            case FontRole::Emoji:
                push(data.settings.emoji_font_family.cpp_string());
                if (data.settings.emoji_policy == EmojiPolicy::PreferEmbedded) {
                    push(family_of(data.bundled_emoji));
                    append_platform(chain, PlatformFontKind::Emoji);
                } else {
                    append_platform(chain, PlatformFontKind::Emoji);
                    push(family_of(data.bundled_emoji));
                }
                break;
            case FontRole::Symbols: append_platform(chain, PlatformFontKind::Symbols); break;
            case FontRole::Math: append_platform(chain, PlatformFontKind::Math); break;
            case FontRole::Cjk: {
                const vector<string> cjk = cjk_chain(data);
                chain.insert(chain.end(), cjk.begin(), cjk.end());
                break;
            }
            case FontRole::Count: break;
            }
            return chain;
        }

        std::optional<FontFaceInfo> resolve_role(Data &data, FontRole role, FontQuery query, int depth);

        /// The first of `names` that is installed (a generic name resolves through its role) and covers at least `minimum` of `need`.
        std::optional<FontFaceInfo> resolve_names(Data &data, std::span<const string> names, FontQuery query, int depth, GlyphGroup need,
                                                  f32 minimum) {
            const std::shared_ptr<const FontCatalog> catalog = catalog_of(data);
            for (const string &name : names) {
                query.family = name;
                if (const FontFaceInfo *face = catalog->match(query); face != nullptr && covers(*face, need, minimum)) {
                    return *face;
                }
                if (const std::optional<FontRole> generic = font_role_from_name(name); generic && depth < max_generic_depth) {
                    if (std::optional<FontFaceInfo> face = resolve_role(data, *generic, query, depth + 1);
                        face && covers(*face, need, minimum)) {
                        return face;
                    }
                }
            }
            return std::nullopt;
        }

        std::optional<FontFaceInfo> resolve_role(Data &data, FontRole role, FontQuery query, int depth) {
            const std::shared_ptr<const FontCatalog> catalog = catalog_of(data);
            if (role == FontRole::Emoji || role == FontRole::Symbols || role == FontRole::Math || role == FontRole::Cjk) {
                query.weight = role == FontRole::Cjk ? query.weight : 400;
                query.italic = role == FontRole::Cjk ? query.italic : false;
            }
            const vector<string> chain = role_chain(data, role);
            switch (role) {
            case FontRole::Emoji:
                if (auto face = resolve_names(data, chain, query, depth, GlyphGroup::Emoji, 0.1f)) {
                    return face;
                }
                if (const FontFaceInfo *face = catalog->best_for_group(GlyphGroup::Emoji, query, 0.3f, false, true)) {
                    return *face;
                }
                return std::nullopt;
            case FontRole::Symbols:
                if (auto face = resolve_names(data, chain, query, depth, GlyphGroup::Symbols, 0.2f)) {
                    return face;
                }
                if (const FontFaceInfo *face = catalog->best_for_group(GlyphGroup::Symbols, query, 0.4f)) {
                    return *face;
                }
                return std::nullopt;
            case FontRole::Math:
                if (auto face = resolve_names(data, chain, query, depth, GlyphGroup::Math, 0.2f)) {
                    return face;
                }
                if (const FontFaceInfo *face = catalog->best_for_group(GlyphGroup::Math, query, 0.4f)) {
                    return *face;
                }
                return std::nullopt;
            case FontRole::Cjk:
                // A subset font (the bundled Maple CN carries the commonly used Han, not all 21,000 in the block) still counts.
                if (auto face = resolve_names(data, chain, query, depth, GlyphGroup::Han, 0.15f)) {
                    return face;
                }
                if (const FontFaceInfo *face = catalog->best_for_group(GlyphGroup::Han, query, 0.5f)) {
                    return *face;
                }
                return std::nullopt;
            default: break;
            }
            if (auto face = resolve_names(data, chain, query, depth, GlyphGroup::Count, 0.0f)) {
                return face;
            }
            // Nothing the role names is installed: the bundled font is always there.
            if (data.bundled_ui) {
                return data.bundled_ui;
            }
            return std::nullopt;
        }

        std::optional<FontFaceInfo> resolve_group_locked(Data &data, GlyphGroup group, const FontQuery &query) {
            const std::shared_ptr<const FontCatalog> catalog = catalog_of(data);
            const bool mono_preferred = false;

            if (!data.group_families[static_cast<usize>(group)].empty()) {
                if (auto face = resolve_names(data, data.group_families[static_cast<usize>(group)], query, 0, group, 0.2f)) {
                    return face;
                }
            }
            switch (group) {
            case GlyphGroup::Han:
            case GlyphGroup::Kana:
            case GlyphGroup::Hangul: {
                const vector<string> chain = cjk_chain(data);
                if (auto face = resolve_names(data, chain, query, 0, group, 0.15f)) {
                    return face;
                }
                if (const FontFaceInfo *face = catalog->best_for_group(group, query, 0.3f, mono_preferred)) {
                    return *face;
                }
                return std::nullopt;
            }
            case GlyphGroup::Emoji: return resolve_role(data, FontRole::Emoji, query, 0);
            case GlyphGroup::Symbols: return resolve_role(data, FontRole::Symbols, query, 0);
            case GlyphGroup::Math: return resolve_role(data, FontRole::Math, query, 0);
            default: break;
            }
            // A script: the platform's own UI fonts first (they look like the rest of the system), then whichever installed font covers it best.
            vector<string> platform;
            append_platform(platform, PlatformFontKind::SystemUi);
            append_platform(platform, PlatformFontKind::Sans);
            if (auto face = resolve_names(data, platform, query, 0, group, 0.6f)) {
                return face;
            }
            if (const FontFaceInfo *face = catalog->best_for_group(group, query, 0.6f, mono_preferred)) {
                return *face;
            }
            return std::nullopt;
        }

        TextExpected<std::shared_ptr<const Font>> load_locked(Data &data, const FontFaceInfo &face, u16 weight,
                                                              std::span<const FontVariationSetting> variations = {}) {
            // The axis positions to apply: the caller's `font-variation-settings`, and `weight` on `wght` unless they set it themselves.
            vector<Font::Variation> axes;
            string key = face.key();
            const auto set_axis = [&axes](std::string_view tag, f32 value) {
                Font::Variation variation{};
                std::memcpy(variation.tag, tag.data(), std::min<usize>(tag.size(), 4));
                variation.value = value;
                axes.push_back(variation);
            };
            const bool explicit_weight = std::ranges::any_of(variations, [](const FontVariationSetting &v) { return v.tag == "wght"; });
            if (face.weight_max != 0 && weight != 0 && !explicit_weight) {
                set_axis("wght", static_cast<f32>(std::clamp(weight, face.weight_min, face.weight_max)));
            }
            if (face.variable) {
                for (const FontVariationSetting &variation : variations) {
                    if (variation.tag.size() == 4) {
                        set_axis(variation.tag, variation.value);
                    }
                }
            }
            for (const Font::Variation &axis : axes) {
                key += "@" + string{axis.tag, 4} + "=" + std::to_string(axis.value);
            }
            if (const auto cached = data.fonts.find(key); cached != data.fonts.end()) {
                return cached->second;
            }
            TextExpected<Font> loaded = face.embedded.empty() ? Font::load_file(face.file_path, face.face_index)
                                                              : Font::load_static(face.embedded, face.face_index);
            if (!loaded) {
                return unexpected(loaded.error());
            }
            if (!axes.empty()) {
                loaded->set_variations(axes);
            }
            std::shared_ptr<const Font> font = std::make_shared<Font>(std::move(*loaded));
            data.fonts.emplace(std::move(key), font);
            return font;
        }

        /// Loads `face`, reporting (once) and returning nothing when it cannot be.
        std::optional<ResolvedFontStack::Entry> load_entry(Data &data, const FontFaceInfo &face, u16 weight,
                                                           std::span<const FontVariationSetting> variations = {}) {
            TextExpected<std::shared_ptr<const Font>> font = load_locked(data, face, weight, variations);
            if (!font) {
                if (data.reported_failures.insert(face.key()).second) {
                    Foundation::log_warn("font '{}' ({}) could not be loaded: {}", face.family.cpp_string(), face.key(),
                                         font.error().message.cpp_string());
                }
                return std::nullopt;
            }
            return ResolvedFontStack::Entry{.face = face, .font = std::move(*font)};
        }

        string request_key(const StackRequest &request) {
            string key = string{font_role_name(request.role)} + "|" + std::to_string(request.weight) + (request.italic ? "i" : "n") +
                         (request.emoji ? "e" : "-") + (request.fallbacks ? "f" : "-");
            for (const string &family : request.emoji_families) {
                key += "|E" + family;
            }
            for (const string &family : request.fallback_families) {
                key += "|F" + family;
            }
            for (const string &family : request.families) {
                key += "|" + family;
            }
            key += "#";
            for (const GlyphGroup group : request.groups) {
                key += std::to_string(static_cast<int>(group)) + ",";
            }
            key += "#" + join_feature_specifications(variant_features(request.variants)) + "#" + join_feature_specifications(request.features);
            key += "#" + request.language + "#";
            for (const FontVariationSetting &variation : request.variations) {
                key += variation.tag + "=" + std::to_string(variation.value) + ",";
            }
            return key;
        }

        std::shared_ptr<const ResolvedFontStack> build_locked(Data &data, const StackRequest &request) {
            const string key = request_key(request);
            if (const auto cached = data.stacks.find(key); cached != data.stacks.end()) {
                return cached->second;
            }
            ensure_bundled(data);
            const FontQuery style{.weight = request.weight, .italic = request.italic};

            // The language picks the regional CJK fonts for the duration of this build.
            struct VariantScope {
                Data &data;
                ~VariantScope() { data.active_variant.reset(); }
            } variant_scope{data};
            if (!request.language.empty()) {
                data.active_variant = cjk_variant_for_locale(request.language);
            }

            // Primary: the request's own families, then the role's chain.
            std::optional<FontFaceInfo> primary_face;
            if (!request.families.empty()) {
                primary_face = resolve_names(data, request.families, style, 0, GlyphGroup::Count, 0.0f);
            }
            if (!primary_face) {
                primary_face = resolve_role(data, request.role, style, 0);
            }
            if (!primary_face) {
                primary_face = data.bundled_ui;
            }
            std::optional<ResolvedFontStack::Entry> primary;
            if (primary_face) {
                primary = load_entry(data, *primary_face, request.weight, request.variations);
            }
            if (!primary && data.bundled_ui) {
                primary = load_entry(data, *data.bundled_ui, request.weight, request.variations);
            }
            if (!primary) {
                Foundation::log_error("no usable font: neither the requested one nor the bundled default could be loaded");
                return nullptr;
            }

            std::unordered_set<string> chosen;
            chosen.insert(primary->face.key());

            std::optional<ResolvedFontStack::Entry> emoji;
            if (request.emoji && !primary->face.color) {
                std::optional<FontFaceInfo> face;
                if (!request.emoji_families.empty()) {
                    face = resolve_names(data, request.emoji_families, FontQuery{}, 0, GlyphGroup::Emoji, 0.1f);
                }
                if (!face) {
                    face = resolve_role(data, FontRole::Emoji, FontQuery{}, 0);
                }
                if (face && chosen.insert(face->key()).second) {
                    emoji = load_entry(data, *face, 0);
                }
            }

            vector<ResolvedFontStack::Entry> fallbacks;
            const auto add = [&](const FontFaceInfo &face) {
                if (fallbacks.size() >= max_fallbacks || !chosen.insert(face.key()).second) {
                    return false;
                }
                if (std::optional<ResolvedFontStack::Entry> entry = load_entry(data, face, request.weight, request.variations)) {
                    fallbacks.push_back(std::move(*entry));
                    return true;
                }
                return false;
            };
            // The application's own fallbacks, in its order, come before any the engine picks (and stay when `fallbacks` is off).
            for (const string &name : request.fallback_families) {
                if (const std::optional<FontFaceInfo> face = resolve_names(data, std::span<const string>{&name, 1}, style, 0, GlyphGroup::Count, 0.0f)) {
                    add(*face);
                }
            }
            if (request.fallbacks) {
                const std::shared_ptr<const FontCatalog> catalog = catalog_of(data);
                const vector<GlyphGroup> groups = request.groups.empty()
                                                      ? vector<GlyphGroup>(default_fallback_groups().begin(), default_fallback_groups().end())
                                                      : request.groups;
                const auto already_covered = [&](GlyphGroup group) {
                    if (covers(primary->face, group, 0.9f)) {
                        return true;
                    }
                    return std::ranges::any_of(fallbacks, [&](const ResolvedFontStack::Entry &entry) { return covers(entry.face, group, 0.9f); });
                };
                for (const GlyphGroup group : groups) {
                    if (group == GlyphGroup::Emoji || already_covered(group)) {
                        continue;
                    }
                    const std::optional<FontFaceInfo> face = resolve_group_locked(data, group, style);
                    if (!face) {
                        continue;
                    }
                    add(*face);
                    // A subset font (or one with holes) leaves rare characters bare: back it with the best complete font as well.
                    if (!covers(*face, group, 0.9f)) {
                        if (const FontFaceInfo *completer = catalog->best_for_group(group, style, 0.6f)) {
                            add(*completer);
                        }
                    }
                }
            }

            // Worked out before `primary` is moved from.
            const bool face_is_bold = primary->face.weight >= 600 || (primary->face.weight_max != 0 && primary->face.weight_max >= request.weight);
            const bool synthetic_bold = request.weight >= 600 && !face_is_bold;
            const bool synthetic_italic = request.italic && !primary->face.italic;
            // Features: keep the entries the shaper accepts, and note the switched-on ones the primary font defines nothing for.
            vector<string> accepted;
            vector<string> unsupported;
            // Variants first, explicit features after: a later entry for the same tag overrides an earlier one.
            vector<string> specifications = variant_features(request.variants);
            specifications.insert(specifications.end(), request.features.begin(), request.features.end());
            for (const string &specification : specifications) {
                const UString text{specification};
                const auto parsed = parse_feature_settings(text.as_ustr());
                if (!parsed || parsed->size() != 1) {
                    Foundation::log_warn("font feature '{}' is not a valid OpenType feature expression and is ignored", specification);
                    continue;
                }
                accepted.push_back(specification);
                const OpenTypeFeatureSetting &setting = parsed->front();
                if (setting.value != 0 && !font_has_feature(*primary->font, setting.tag)) {
                    unsupported.push_back(feature_tag_string(setting.tag));
                }
            }
            auto stack = std::make_shared<ResolvedFontStack>();
            stack->assemble(std::move(*primary), std::move(emoji), std::move(fallbacks), synthetic_bold, synthetic_italic);
            stack->set_features(join_feature_specifications(accepted), std::move(unsupported));
            stack->set_language(request.language);
            Foundation::log_trace("font stack {}:\n{}", key, stack->describe());
            data.stacks.emplace(key, stack);
            return stack;
        }

    } // namespace

    struct FontManager::State {
        Async::Mutex<Data> data;
        std::once_flag prewarm_once;
        std::jthread prewarm_thread;
    };

    FontManager::FontManager() : state_(std::make_unique<State>()) {}
    FontManager::~FontManager() = default;

    FontManager &FontManager::global() {
        static FontManager manager;
        return manager;
    }

    void FontManager::configure(FontSettings settings) {
        auto data = state_->data.lock();
        data->extra_scanned = data->extra_scanned && data->settings.extra_search_directories == settings.extra_search_directories;
        data->settings = std::move(settings);
        invalidate(*data);
    }

    FontSettings FontManager::settings() const {
        auto data = state_->data.lock();
        return data->settings;
    }

    void FontManager::set_role_families(FontRole role, vector<string> families) {
        if (role == FontRole::Count) {
            return;
        }
        auto data = state_->data.lock();
        data->role_families[static_cast<usize>(role)] = std::move(families);
        data->stacks.clear();
    }

    void FontManager::set_group_families(GlyphGroup group, vector<string> families) {
        if (group == GlyphGroup::Count) {
            return;
        }
        auto data = state_->data.lock();
        data->group_families[static_cast<usize>(group)] = std::move(families);
        data->stacks.clear();
    }

    usize FontManager::register_font_path(const std::filesystem::path &path) {
        std::error_code error;
        vector<FontFaceInfo> faces;
        if (std::filesystem::is_directory(path, error)) {
            const string directory = path.string();
            faces = scan_font_directories(std::span<const string>{&directory, 1});
        } else {
            faces = read_font_file(path);
        }
        const usize added = faces.size();
        auto data = state_->data.lock();
        ensure_bundled(*data);
        for (FontFaceInfo &face : faces) {
            data->registered.push_back(std::move(face));
        }
        if (added != 0) {
            invalidate(*data);
        }
        return added;
    }

    usize FontManager::register_font_bytes(std::span<const std::byte> bytes) {
        vector<FontFaceInfo> faces = read_font_memory(bytes);
        const usize added = faces.size();
        auto data = state_->data.lock();
        ensure_bundled(*data);
        for (FontFaceInfo &face : faces) {
            data->registered.push_back(std::move(face));
        }
        if (added != 0) {
            invalidate(*data);
        }
        return added;
    }

    void FontManager::prewarm() {
        std::call_once(state_->prewarm_once, [this] {
            state_->prewarm_thread = std::jthread([] {
                try {
                    (void)FontCatalog::system();
                } catch (...) {
                    // a failed scan surfaces on the first real lookup
                }
            });
        });
    }

    std::shared_ptr<const FontCatalog> FontManager::catalog() {
        auto data = state_->data.lock();
        return catalog_of(*data);
    }

    vector<string> FontManager::families() { return catalog()->families(); }

    vector<string> FontManager::search_directories() {
        vector<string> directories;
        {
            auto data = state_->data.lock();
            if (data->settings.use_system_fonts) {
                directories = font_search_directories();
            }
            for (const string &extra : data->settings.extra_search_directories) {
                directories.push_back(extra);
            }
        }
        for (string &directory : FontCatalog::application_font_directories()) {
            directories.push_back(std::move(directory));
        }
        return directories;
    }

    TextExpected<std::shared_ptr<const Font>> FontManager::load(const FontFaceInfo &face, u16 weight) {
        auto data = state_->data.lock();
        return load_locked(*data, face, weight);
    }

    std::optional<FontFaceInfo> FontManager::find_face(const FontQuery &query) {
        auto data = state_->data.lock();
        const string names[] = {query.family};
        const FontQuery style{.weight = query.weight, .italic = query.italic, .width = query.width};
        return resolve_names(*data, names, style, 0, GlyphGroup::Count, 0.0f);
    }

    vector<OpenTypeFeature> FontManager::features_of(const FontFaceInfo &face, const ustr &script, const ustr &language) {
        const TextExpected<std::shared_ptr<const Font>> font = load(face);
        return font ? available_features(**font, script, language) : vector<OpenTypeFeature>{};
    }

    TextExpected<std::shared_ptr<const Font>> FontManager::load_family(const FontQuery &query) {
        auto data = state_->data.lock();
        const string names[] = {query.family};
        const FontQuery style{.weight = query.weight, .italic = query.italic, .width = query.width};
        std::optional<FontFaceInfo> face = resolve_names(*data, names, style, 0, GlyphGroup::Count, 0.0f);
        if (!face) {
            return text_error(TextErrorCode::LoadFailed, UString{"no installed font matches '" + query.family + "'"});
        }
        return load_locked(*data, *face, query.weight);
    }

    std::optional<FontFaceInfo> FontManager::resolve(FontRole role, const FontQuery &query) {
        auto data = state_->data.lock();
        return resolve_role(*data, role, query, 0);
    }

    std::optional<FontFaceInfo> FontManager::resolve_group(GlyphGroup group, const FontQuery &query) {
        auto data = state_->data.lock();
        return resolve_group_locked(*data, group, query);
    }

    std::shared_ptr<const ResolvedFontStack> FontManager::build_stack(const StackRequest &request) {
        auto data = state_->data.lock();
        return build_locked(*data, request);
    }

    std::shared_ptr<const ResolvedFontStack> FontManager::default_ui_stack() { return build_stack(StackRequest{}); }

    FontFamilyStacks FontManager::build_family(const StackRequest &request) {
        StackRequest variant = request;
        FontFamilyStacks out;
        variant.weight = 400;
        variant.italic = false;
        out.regular = build_stack(variant);
        variant.weight = 700;
        out.bold = build_stack(variant);
        variant.weight = 400;
        variant.italic = true;
        out.italic = build_stack(variant);
        variant.weight = 700;
        out.bold_italic = build_stack(variant);
        return out;
    }

    CjkVariant FontManager::cjk_variant() const {
        auto data = state_->data.lock();
        return variant_of(*data);
    }

} // namespace SFT::Text
