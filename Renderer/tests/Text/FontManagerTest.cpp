#include <Renderer/Text/Text.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

namespace fs = std::filesystem;
using namespace SFT::Text;

int failures = 0;

#define CHECK(condition)                                                                                                 \
    do {                                                                                                                 \
        if (!(condition)) {                                                                                              \
            ++failures;                                                                                                  \
            SFT::Foundation::log_error("FontManagerTest check failed: {} ({}:{})", #condition, __FILE__, __LINE__);      \
        }                                                                                                                \
    } while (false)

/// The repository's `Fonts` directory, found by walking up from the working directory (tests run from the build tree).
std::string find_bundled_fonts_directory() {
    std::error_code error;
    for (fs::path directory = fs::current_path(error); !directory.empty(); directory = directory.parent_path()) {
        if (fs::exists(directory / "Fonts" / "MapleMono-NF-Regular.ttf", error)) {
            return (directory / "Fonts").string();
        }
        if (directory == directory.parent_path()) {
            break;
        }
    }
    return {};
}

bool covers_codepoint(const ResolvedFontStack &stack, char32_t codepoint) {
    const auto has = [codepoint](const FontFaceInfo &face) { return face.coverage && face.coverage->contains(codepoint); };
    if (has(stack.primary_face())) {
        return true;
    }
    if (const auto *emoji = stack.emoji_entry(); emoji != nullptr && has(emoji->face)) {
        return true;
    }
    for (const auto &entry : stack.fallback_entries()) {
        if (has(entry.face)) {
            return true;
        }
    }
    return false;
}

void glyph_groups() {
    for (usize i = 0; i < glyph_group_count; ++i) {
        const auto group = static_cast<GlyphGroup>(i);
        char32_t previous_last = 0;
        bool first = true;
        for (const CodepointRange &range : glyph_group_ranges(group)) {
            CHECK(range.first <= range.last);
            CHECK(first || range.first > previous_last);
            previous_last = range.last;
            first = false;
        }
        CHECK(glyph_group_size(group) > 0);
        CHECK(glyph_group_from_name(glyph_group_name(group)) == group);
    }
    CHECK(glyph_group_of(U'a') == GlyphGroup::Latin);
    CHECK(glyph_group_of(U'я') == GlyphGroup::Cyrillic);
    CHECK(glyph_group_of(U'あ') == GlyphGroup::Kana);
    CHECK(glyph_group_of(U'한') == GlyphGroup::Hangul);
    CHECK(glyph_group_of(U'中') == GlyphGroup::Han);
    CHECK(glyph_group_of(U'∑') == GlyphGroup::Math);
    CHECK(glyph_group_of(U'😀') == GlyphGroup::Emoji);
    CHECK(glyph_group_of(0x7F) == GlyphGroup::Count);

    CHECK(cjk_variant_for_locale("zh_CN.UTF-8") == CjkVariant::Simplified);
    CHECK(cjk_variant_for_locale("zh-TW") == CjkVariant::Traditional);
    CHECK(cjk_variant_for_locale("zh_HK") == CjkVariant::Traditional);
    CHECK(cjk_variant_for_locale("ja_JP.UTF-8") == CjkVariant::Japanese);
    CHECK(cjk_variant_for_locale("ko") == CjkVariant::Korean);
    CHECK(cjk_variant_for_locale("en_US.UTF-8") == CjkVariant::Simplified);

    const FontCoverage coverage{{CodepointRange{0x20, 0x7E}, CodepointRange{0x4E00, 0x4E0F}}};
    CHECK(coverage.contains(U'A'));
    CHECK(!coverage.contains(0x1F));
    CHECK(coverage.contains(0x4E0F));
    CHECK(!coverage.contains(0x4E10));
    CHECK(coverage.size() == 0x5F + 0x10);
    CHECK(coverage.fraction_of(GlyphGroup::Han) > 0.0f && coverage.fraction_of(GlyphGroup::Han) < 0.01f);
    CHECK(coverage.fraction_of(GlyphGroup::Thai) == 0.0f);
}

void platform_directories() {
    for (const std::string &directory : font_search_directories()) {
        std::error_code error;
        CHECK(fs::is_directory(directory, error));
    }
#if !defined(__EMSCRIPTEN__)
    CHECK(!platform_font_families(PlatformFontKind::Mono).empty());
    CHECK(!platform_font_families(PlatformFontKind::Emoji).empty());
    CHECK(!platform_font_families(PlatformFontKind::CjkJapanese).empty());
#endif
    CHECK(normalize_family_name("Noto Sans CJK-SC") == normalize_family_name("notosanscjksc"));
}

void fontconfig_parsing() {
    const fs::path root = fs::temp_directory_path() / "sturdy_fontconfig_test";
    std::error_code error;
    fs::remove_all(root, error);
    fs::create_directories(root / "conf.d");
    {
        std::ofstream conf(root / "fonts.conf");
        conf << "<?xml version=\"1.0\"?>\n<fontconfig>\n<dir>/opt/fonts/a</dir>\n<dirs>/not/a/dir</dirs>\n"
                "<dir prefix=\"xdg\">fonts</dir>\n<dir prefix=\"cwd\">relative</dir>\n<dir>~/mine</dir>\n</fontconfig>\n";
        std::ofstream snippet(root / "conf.d" / "10-extra.conf");
        snippet << "<fontconfig><dir>/opt/fonts/b</dir></fontconfig>";
        std::ofstream ignored(root / "conf.d" / "README");
        ignored << "<dir>/not/read</dir>";
    }
    const std::vector<std::string> directories = fontconfig_directories((root / "fonts.conf").string());
    const auto has = [&](const std::string &wanted) { return std::ranges::find(directories, wanted) != directories.end(); };
    CHECK(has("/opt/fonts/a"));
    CHECK(has("/opt/fonts/b"));
    CHECK(!has("/not/a/dir"));
    CHECK(!has("/not/read"));
    CHECK(!has("relative"));
    CHECK(directories.size() == 4); // a, xdg fonts, ~/mine, b
    CHECK(fontconfig_directories("/definitely/not/here.conf").empty());
    fs::remove_all(root, error);
}

void catalog_of_bundled_fonts(const std::string &fonts_directory) {
    const FontCatalog catalog = FontCatalog::scan(std::span<const std::string>{&fonts_directory, 1});
    CHECK(!catalog.empty());

    const FontFaceInfo *maple = catalog.match(FontQuery{.family = "Maple Mono NF"});
    CHECK(maple != nullptr);
    if (maple != nullptr) {
        CHECK(maple->monospace);
        CHECK(!maple->color);
        CHECK(maple->weight == 400);
        CHECK(maple->coverage && maple->coverage->contains(U'A'));
        // Spacing and case do not matter, and a heavier request still finds the only (regular) face.
        CHECK(catalog.match(FontQuery{.family = "maple-mono nf", .weight = 800}) == maple);
    }
    CHECK(catalog.match(FontQuery{.family = "No Such Family"}) == nullptr);

    const FontFaceInfo *emoji = catalog.best_for_group(GlyphGroup::Emoji, FontQuery{}, 0.3f, false, true);
    CHECK(emoji != nullptr);
    if (emoji != nullptr) {
        CHECK(emoji->color);
        CHECK(emoji->coverage->contains(U'😀'));
    }

    const FontFaceInfo *han = catalog.best_for_group(GlyphGroup::Han, FontQuery{}, 0.15f);
    CHECK(han != nullptr);
    CHECK(catalog.best_for_codepoint(U'中', FontQuery{}) != nullptr);
    CHECK(catalog.best_for_codepoint(0x10FFFE, FontQuery{}) == nullptr);

    // The legacy API keeps working on top of the same scan.
    const vector<FontFaceInfo> discovered = discover_fonts(std::span<const std::string>{&fonts_directory, 1});
    CHECK(discovered.size() == catalog.faces().size());
    const FontDatabase database{discovered};
    CHECK(database.find("Maple Mono NF"_ustr, false, false).has_value());
    CHECK(database.find("Maple Mono NF"_ustr, true, false).has_value());
}

void manager_with_bundled_fonts(const std::string &fonts_directory) {
    FontManager manager;
    manager.configure(FontSettings{.extra_search_directories = {fonts_directory}, .use_system_fonts = false});

    const std::shared_ptr<const ResolvedFontStack> ui = manager.default_ui_stack();
    CHECK(ui != nullptr);
    if (ui == nullptr) {
        return;
    }
    SFT::Foundation::log_info("default UI stack:\n{}", ui->describe());
    CHECK(ui->primary_face().monospace);
    CHECK(!ui->synthetic_bold());
    CHECK(manager.default_ui_stack() == ui); // cached
    CHECK(ui->emoji() != nullptr && ui->emoji_is_color());
    CHECK(covers_codepoint(*ui, U'A'));
    CHECK(covers_codepoint(*ui, U'中'));
    CHECK(covers_codepoint(*ui, U'😀'));

    // The stack is usable for shaping as is: a Latin run, a CJK run and an emoji run come out in different fonts.
    const auto shaped = shape_line_with_fallback(ui->stack(), "Hi 中文 😀"_ustr);
    CHECK(shaped.has_value());
    if (shaped) {
        std::vector<u64> font_ids;
        for (const ShapedRun &run : shaped->runs) {
            if (std::ranges::find(font_ids, run.font_id) == font_ids.end()) {
                font_ids.push_back(run.font_id);
            }
        }
        CHECK(font_ids.size() >= 2);
    }

    // OpenType features: requested per stack, validated, and queryable from the font.
    StackRequest featured;
    featured.features = {"calt", "ss01", "cv05=2", "-zero", "not a feature!", "xxxx"};
    const auto with_features = manager.build_stack(featured);
    CHECK(with_features != nullptr);
    if (with_features != nullptr) {
        CHECK(with_features->features() == "calt,ss01,cv05=2,-zero,xxxx");
        CHECK(std::ranges::find(with_features->unsupported_features(), "xxxx") != with_features->unsupported_features().end());
        CHECK(std::ranges::find(with_features->unsupported_features(), "calt") == with_features->unsupported_features().end());
        CHECK(std::ranges::find(with_features->unsupported_features(), "zero") == with_features->unsupported_features().end()); // switched off
        const std::vector<OpenTypeFeature> available = with_features->available_features();
        CHECK(!available.empty());
        const auto find_tag = [&](const char *tag) {
            return std::ranges::find_if(available, [&](const OpenTypeFeature &f) { return f.tag == feature_tag(tag); });
        };
        const auto calt = find_tag("calt");
        CHECK(calt != available.end() && calt->in_gsub && !calt->name.empty());
        CHECK(find_tag("zzzz") == available.end());
        CHECK(font_has_feature(with_features->primary(), feature_tag("calt")));
        CHECK(!font_has_feature(with_features->primary(), feature_tag("xxxx")));
        CHECK(!with_features->scripts().empty());
        for (const OpenTypeFeature &feature : available) {
            SFT::Foundation::log_info("feature {} ({}) '{}' gsub={} gpos={} variants={}", feature_tag_string(feature.tag),
                                      feature.name.cpp_string(), feature.label.cpp_string(), feature.in_gsub, feature.in_gpos, feature.variants);
        }
    }
    CHECK(manager.build_stack(featured) == with_features);                            // cached, features are part of the key
    CHECK(manager.build_stack(StackRequest{}) != with_features);                      // a different request is a different stack
    CHECK(!manager.features_of(ui->primary_face()).empty());

    // Text as vector geometry for modeling tools: positioned outlines in ems, curves flattenable, counters detected, points warpable.
    {
        auto shape = text_vector_shape(ui->stack(), "Oi\n中"_ustr);
        CHECK(shape.has_value());
        if (shape) {
            CHECK(shape->glyphs.size() == 3);
            CHECK(shape->line_count == 2);
            CHECK(shape->has_bounds && shape->bounds.z > shape->bounds.x && shape->bounds.w > shape->bounds.y);
            if (shape->glyphs.size() == 3) {
                CHECK(shape->glyphs[2].line == 1 && shape->glyphs[2].origin.y < shape->glyphs[0].origin.y); // y up, later lines below
                CHECK(shape->glyphs[1].origin.x > shape->glyphs[0].origin.x);                              // pen advances
                const std::vector<FlatContour> flat = flatten_glyph(shape->glyphs[0], 0.002f);
                CHECK(flat.size() == 2);
                CHECK(std::ranges::count_if(flat, [](const FlatContour &c) { return c.hole; }) == 1);
                // Its points lie inside the glyph's bounds, in ems (a capital is a bit under one em tall).
                CHECK(shape->glyphs[0].bounds.w - shape->glyphs[0].bounds.y > 0.4f && shape->glyphs[0].bounds.w - shape->glyphs[0].bounds.y < 1.2f);
            }
            const glm::vec4 before = shape->bounds;
            transform_shape(*shape, [](glm::vec2 p) { return p + glm::vec2{2.0f, 0.0f}; });
            CHECK(std::abs(shape->bounds.x - (before.x + 2.0f)) < 1.0e-4f && std::abs(shape->bounds.y - before.y) < 1.0e-4f);
            const std::string path = to_svg_path(*shape, 100.0f);
            CHECK(!path.empty() && path.front() == 'M' && path.back() == 'Z');
        }
    }

    // CSS-style variants become features (before explicit ones); custom axes and language are carried by the request.
    {
        FontVariants variants;
        variants.caps = CapsVariant::AllSmallCaps;
        variants.figure = NumericFigure::Oldstyle;
        variants.spacing = NumericSpacing::Tabular;
        variants.slashed_zero = true;
        variants.common_ligatures = false;
        variants.kerning = true;
        variants.stylistic_sets = {1, 12};
        variants.character_variants = {{5, 2}};
        const std::vector<std::string> expected{"-liga", "-clig", "kern", "smcp", "c2sc", "onum", "tnum", "zero", "ss01", "ss12", "cv05=2"};
        CHECK(variant_features(variants) == expected);

        StackRequest request;
        request.variants = variants;
        request.features = {"smcp=0", "abcd=3"}; // explicit entries come last and win
        request.variations = {{"GRAD", 25.0f}, {"wght", 500.0f}};
        request.language = "ja";
        const auto stack = manager.build_stack(request);
        CHECK(stack != nullptr);
        if (stack != nullptr) {
            CHECK(stack->features() == "-liga,-clig,kern,smcp,c2sc,onum,tnum,zero,ss01,ss12,cv05=2,smcp=0,abcd=3");
            CHECK(stack->language() == "ja");
            // A tag no font defines is carried through and reported, not rejected.
            CHECK(std::ranges::find(stack->unsupported_features(), "abcd") != stack->unsupported_features().end());
            CHECK(stack->axes().size() == stack->primary().variation_axes().size());
        }
        CHECK(manager.build_stack(request) == stack);
        request.language = "ko";
        CHECK(manager.build_stack(request) != stack);
    }

    // Weight and slant that no face provides are reported so the UI can synthesize them.
    StackRequest bold_italic;
    bold_italic.weight = 700;
    bold_italic.italic = true;
    const auto synthetic = manager.build_stack(bold_italic);
    CHECK(synthetic != nullptr && synthetic->synthetic_bold() && synthetic->synthetic_italic());

    // Generic names stand for their roles.
    StackRequest generic;
    generic.families = {"monospace"};
    const auto mono = manager.build_stack(generic);
    CHECK(mono != nullptr && mono->primary_face().monospace);

    // Roles can be re-pointed; the CJK role resolves to the bundled Maple CN under the default policy.
    const std::optional<FontFaceInfo> cjk = manager.resolve(FontRole::Cjk);
    CHECK(cjk.has_value() && cjk->coverage && cjk->coverage->contains(U'中'));
    manager.set_role_families(FontRole::Serif, {"Maple Mono NF CN"});
    const std::optional<FontFaceInfo> serif = manager.resolve(FontRole::Serif);
    CHECK(serif.has_value() && serif->coverage && serif->coverage->contains(U'中'));

    // Faces load once and are shared.
    const auto first = manager.load(ui->primary_face());
    const auto second = manager.load(ui->primary_face());
    CHECK(first.has_value() && second.has_value() && first->get() == second->get());
    CHECK(manager.load_family(FontQuery{.family = "serif"}).has_value());
    CHECK(!manager.load_family(FontQuery{.family = "No Such Family"}).has_value());

    const FontFamilyStacks family = manager.build_family(StackRequest{});
    CHECK(family.regular && family.bold && family.italic && family.bold_italic);

    CHECK(!manager.families().empty());

    // Embedded-only mode: the bundled fonts alone are a working font set.
    FontManager bundled_only;
    bundled_only.configure(FontSettings{.use_system_fonts = false});
    const auto bare = bundled_only.default_ui_stack();
    CHECK(bare != nullptr && covers_codepoint(*bare, U'A') && covers_codepoint(*bare, U'中'));
}

void system_scan_smoke() {
    const auto start = std::chrono::steady_clock::now();
    const FontCatalog &system = FontCatalog::system();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    SFT::Foundation::log_info("system font scan: {} faces in {} families, {} ms", system.faces().size(), system.families().size(), elapsed.count());
    for (const FontFaceInfo &face : system.faces()) {
        CHECK(face.coverage != nullptr);
        CHECK(face.weight >= 100 && face.weight <= 900);
        if (failures > 20) {
            break;
        }
    }

    // The default manager over the real system: whatever is installed, a stack always comes back and draws Latin.
    FontManager manager;
    const auto stack = manager.default_ui_stack();
    CHECK(stack != nullptr);
    if (stack != nullptr) {
        SFT::Foundation::log_info("default UI stack on this machine:\n{}", stack->describe());
        CHECK(covers_codepoint(*stack, U'A'));
        CHECK(covers_codepoint(*stack, U'中'));
    }
    for (const FontRole role : {FontRole::SystemUi, FontRole::Sans, FontRole::Serif, FontRole::Mono, FontRole::Emoji, FontRole::Symbols,
                                FontRole::Math, FontRole::Cjk}) {
        const std::optional<FontFaceInfo> face = manager.resolve(role);
        SFT::Foundation::log_info("role {} -> {}", font_role_name(role), face ? face->family.cpp_string() + " " + face->subfamily.cpp_string() : std::string{"(none)"});
    }
}

/// The bundled Noto Color Emoji is in every catalog, is the default emoji font, and the application can swap it out.
void bundled_emoji_font() {
    FontManager manager;
    manager.configure(FontSettings{.use_system_fonts = false});

    // Nothing installed and nothing registered: the emoji still come from the binary.
    const std::optional<FontFaceInfo> bundled = manager.resolve(FontRole::Emoji);
    CHECK(bundled.has_value());
    if (bundled) {
        CHECK(bundled->color);
        CHECK(!bundled->embedded.empty());
        CHECK(bundled->coverage && bundled->coverage->contains(U'😀'));
        CHECK(bundled->family.cpp_string().find("Emoji") != std::string::npos);
    }
    const auto stack = manager.default_ui_stack();
    CHECK(stack != nullptr && stack->emoji() != nullptr && stack->emoji_is_color());

    // The platform-first policy still falls back to the bundled font when no system font exists.
    FontSettings prefer_system{.use_system_fonts = false};
    prefer_system.emoji_policy = EmojiPolicy::PreferSystem;
    manager.configure(prefer_system);
    const std::optional<FontFaceInfo> fallback = manager.resolve(FontRole::Emoji);
    CHECK(fallback.has_value() && bundled.has_value() && fallback->key() == bundled->key());

    // A family the application names wins over the bundled one; an unknown one falls through to it.
    FontSettings named{.use_system_fonts = false};
    named.emoji_font_family = SFT::UString{"No Such Emoji Family"};
    manager.configure(named);
    const std::optional<FontFaceInfo> unknown = manager.resolve(FontRole::Emoji);
    CHECK(unknown.has_value() && bundled.has_value() && unknown->key() == bundled->key());
    named.emoji_font_family = bundled ? bundled->family : SFT::UString{};
    manager.configure(named);
    CHECK(manager.resolve(FontRole::Emoji).has_value());

    // `set_role_families` (the override every role has) is honoured for emoji too, and can be cleared again.
    manager.configure(FontSettings{.use_system_fonts = false});
    manager.set_role_families(FontRole::Emoji, {"Maple Mono NF"});
    const std::optional<FontFaceInfo> overridden = manager.resolve(FontRole::Emoji);
    CHECK(overridden.has_value());
    manager.set_role_families(FontRole::Emoji, {});
    const std::optional<FontFaceInfo> restored = manager.resolve(FontRole::Emoji);
    CHECK(restored.has_value() && bundled.has_value() && restored->key() == bundled->key());
}

} // namespace

int main() {
    bundled_emoji_font();
    glyph_groups();
    platform_directories();
    fontconfig_parsing();
    const std::string fonts_directory = find_bundled_fonts_directory();
    if (fonts_directory.empty()) {
        SFT::Foundation::log_warn("FontManagerTest: the repository Fonts directory was not found from {}; skipping the bundled-font checks",
                                  fs::current_path().string());
    } else {
        catalog_of_bundled_fonts(fonts_directory);
        manager_with_bundled_fonts(fonts_directory);
    }
    system_scan_smoke();
    if (failures != 0) {
        SFT::Foundation::log_error("FontManagerTest: {} check(s) failed", failures);
        return 1;
    }
    SFT::Foundation::log_info("FontManagerTest passed");
    return 0;
}
