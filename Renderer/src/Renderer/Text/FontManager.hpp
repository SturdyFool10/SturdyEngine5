#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

#include <Renderer/Text/Error.hpp>
#include <Renderer/Text/Font.hpp>
#include <Renderer/Text/FontCatalog.hpp>
#include <Renderer/Text/FontDatabase.hpp>
#include <Renderer/Text/Features.hpp>
#include <Renderer/Text/FontFallback.hpp>
#include <Renderer/Text/GlyphGroup.hpp>

namespace SFT::Text {

    /// What a piece of text is for. Each role has a default chain of fonts (the engine's bundled Maple, then the platform's own fonts for
    /// that purpose) that an application can override per role.
    enum class FontRole : u8 {
        /// The engine's default interface font: bundled Maple Mono NF, the same on every machine.
        Ui,
        /// Text drawn inside the 3D scene; follows `Ui` unless `FontSettings::default_world_font_family` says otherwise.
        World,
        /// The operating system's own interface font (Segoe UI, SF, Cantarell).
        SystemUi,
        Sans,
        Serif,
        Mono,
        /// Colour emoji: the bundled Noto Color Emoji unless `FontSettings` (or `set_role_families`) names another.
        Emoji,
        Symbols,
        Math,
        /// Chinese, Japanese and Korean ideographs, in the regional form of `FontManager::cjk_variant()`.
        Cjk,
        Count,
    };

    /// A stable lower-case name for `role` ("ui", "serif", "cjk", ...).
    [[nodiscard]] std::string_view font_role_name(FontRole role) noexcept;

    /// The role a generic family name stands for, following CSS: `sans-serif`, `serif`, `monospace`, `ui-monospace`, `system-ui`, `ui-sans-serif`,
    /// `emoji`, `math`, `symbols`, plus the engine's own `ui`, `world` and `cjk`. Case-insensitive.
    [[nodiscard]] std::optional<FontRole> font_role_from_name(std::string_view name) noexcept;

    /// Where the CJK glyphs come from.
    enum class CjkPolicy : u8 {
        /// The bundled Maple CN (Simplified Chinese, and the Han forms Japanese and Korean share) for a Simplified/unknown locale, the platform's
        /// regional font (Hiragino, Malgun Gothic, Noto CJK JP/KR/TC) for the others, with the bundled one as the safety net.
        Auto,
        /// Always the bundled font first: identical output on every machine.
        PreferEmbedded,
        /// The platform's fonts first; the bundled font only when none is installed.
        PreferSystem,
    };

    /// Where the colour emoji come from.
    enum class EmojiPolicy : u8 {
        /// The bundled Noto Color Emoji first: the same emoji on every machine. The platform's emoji font is the fallback.
        PreferEmbedded,
        /// The platform's emoji font first (Apple Color Emoji, Segoe UI Emoji, the installed Noto); the bundled font only when none is installed.
        PreferSystem,
    };

    struct FontSettings {
        /// Replaces bundled Maple as `FontRole::Ui` when that family is installed (or registered).
        UString default_ui_font_family;
        UString default_world_font_family;
        /// The colour emoji family to use instead of the bundled Noto Color Emoji (any installed or registered family). Tried before everything
        /// else in `FontRole::Emoji`'s chain; when it is not found the policy below decides.
        UString emoji_font_family;
        EmojiPolicy emoji_policy = EmojiPolicy::PreferEmbedded;
        /// Scanned in addition to the system's and the application's own `Fonts` directories.
        vector<string> extra_search_directories;
        /// False limits the catalog to the bundled fonts, the application's `Fonts` directories and `extra_search_directories`, which is what a test
        /// or a deterministic-output build wants.
        bool use_system_fonts = true;
        CjkPolicy cjk_policy = CjkPolicy::Auto;
        /// The regional form of Han ideographs to prefer; unset reads the user's locale.
        std::optional<CjkVariant> cjk_variant;
    };

    /// One `font-variation-settings` entry.
    struct FontVariationSetting {
        string tag;
        f32 value = 0.0f;
    };

    /// A request for a font stack: a primary face plus the fallbacks that cover what it lacks.
    struct StackRequest {
        FontRole role = FontRole::Ui;
        /// Families to try before the role's own chain. Generic names (`monospace`, `serif`, ...) stand for the role they name.
        vector<string> families;
        /// CSS weight; faces are chosen by it, and a family without a heavy enough face reports `synthetic_bold`.
        u16 weight = 400;
        bool italic = false;
        /// Attach the colour emoji font.
        bool emoji = true;
        /// Emoji families to try before the manager's `FontRole::Emoji` chain (this stack only); the first that is installed or registered wins.
        vector<string> emoji_families;
        /// Families attached as fallbacks, in order, right after the primary and emoji font and before the ones the engine picks by coverage
        /// (the CJK font first, then the user's extras, say). They stay when `fallbacks` is false; one not installed is skipped.
        vector<string> fallback_families;
        /// Attach fallbacks for the glyph groups the primary does not cover (CJK, symbols, other scripts).
        bool fallbacks = true;
        /// The glyph groups to cover; empty means `default_fallback_groups()`.
        vector<GlyphGroup> groups;
        /// OpenType features to apply to all text shaped with the stack: `liga`, `-calt`, `+kern`, `ss01`, `cv05=2`, `zero`, `smcp`, `tnum`.
        /// Anything `parse_feature_settings` accepts; an entry it rejects is dropped with a warning. A feature the primary font does not
        /// define is harmless and listed in `ResolvedFontStack::unsupported_features`.
        vector<string> features;
        /// CSS-style variants (small caps, numeric styles, ligature control, East Asian forms, stylistic sets, character variants), turned into
        /// features that come *before* `features`, so an explicit entry there wins over a variant.
        FontVariants variants;
        /// `font-variation-settings`: variable-font axes by four-character tag, registered (`wght`, `wdth`, `slnt`, `ital`, `opsz`) or custom
        /// (`GRAD`, `XTRA`, whatever the font defines). Axes the font lacks are ignored. `weight` sets `wght` unless this lists it.
        vector<FontVariationSetting> variations;
        /// BCP 47 language of the text (`ja`, `zh-Hant`, `tr`): selects the regional CJK fonts and is passed to the shaper so `locl` forms apply.
        string language;
    };

    /// A font stack with its fonts: everything `FontStack` points at is owned here, so it stays valid as long as the stack is held.
    class ResolvedFontStack {
      public:
        struct Entry {
            FontFaceInfo face;
            std::shared_ptr<const Font> font;
        };

        ResolvedFontStack() = default;
        ResolvedFontStack(const ResolvedFontStack &) = delete;
        ResolvedFontStack &operator=(const ResolvedFontStack &) = delete;

        /// Fills the stack in and wires `stack()` to its own fonts. `FontManager::build_stack` is the one caller; the object must not move
        /// afterwards (the view points into it), so it lives behind a `shared_ptr`.
        void assemble(Entry primary, std::optional<Entry> emoji, vector<Entry> fallbacks, bool synthetic_bold, bool synthetic_italic);

        /// The view the shaper and the UI consume.
        [[nodiscard]] const FontStack &stack() const noexcept { return stack_; }
        [[nodiscard]] const Font &primary() const noexcept { return *primary_.font; }
        [[nodiscard]] const FontFaceInfo &primary_face() const noexcept { return primary_.face; }
        [[nodiscard]] const Font *emoji() const noexcept { return emoji_ ? emoji_->font.get() : nullptr; }
        [[nodiscard]] bool emoji_is_color() const noexcept { return emoji_ && emoji_->face.color; }
        /// The fallback fonts in order, for `UI::Context::register_font`.
        [[nodiscard]] std::span<const Font *const> fallback_fonts() const noexcept { return fallback_pointers_; }
        [[nodiscard]] std::span<const Entry> fallback_entries() const noexcept { return fallbacks_; }
        [[nodiscard]] const Entry *emoji_entry() const noexcept { return emoji_ ? &*emoji_ : nullptr; }

        /// The requested weight/slant is heavier/slanted than the primary face, so draw it with synthesized bold/italic (the UI's
        /// `RichTextSpan::bold` / `italic`).
        [[nodiscard]] bool synthetic_bold() const noexcept { return synthetic_bold_; }
        [[nodiscard]] bool synthetic_italic() const noexcept { return synthetic_italic_; }

        /// One line per face -- role, family, style, where it came from -- for logs.
        [[nodiscard]] string describe() const;

        /// The request's features as the comma-separated list the shaper and `UI::Context::set_font_features` take (validated; may be empty).
        [[nodiscard]] const string &features() const noexcept { return features_; }
        /// Requested features (switched on) that the primary font defines nothing for.
        [[nodiscard]] const vector<string> &unsupported_features() const noexcept { return unsupported_features_; }
        /// A number unique to this stack for the life of the process, for keys that must never confuse two stacks' glyphs (the glyph atlas).
        [[nodiscard]] u64 serial() const noexcept { return serial_; }
        /// The language the stack was requested for (empty when none); the UI hands it to the shaper.
        [[nodiscard]] const string &language() const noexcept { return language_; }
        void set_language(string language) { language_ = std::move(language); }
        /// The variation axes of the primary font (registered and custom), with the font's names for them.
        [[nodiscard]] vector<FontAxis> axes() const { return font_axes(*primary_.font); }
        /// What the primary font can do: every `GSUB`/`GPOS` feature (ligatures, small caps, stylistic sets, ...) with its description, the
        /// font's own label for it and the table it lives in, optionally narrowed to a script (`Latn`, `Arab`) and language.
        [[nodiscard]] vector<OpenTypeFeature> available_features(const ustr &script = ustr{}, const ustr &language = ustr{}) const;
        /// The scripts the primary font has layout features for.
        [[nodiscard]] vector<string> scripts() const;
        void set_features(string features, vector<string> unsupported) {
            features_ = std::move(features);
            unsupported_features_ = std::move(unsupported);
        }

      private:
        u64 serial_ = 0;
        string features_;
        string language_;
        vector<string> unsupported_features_;
        Entry primary_;
        std::optional<Entry> emoji_;
        vector<Entry> fallbacks_;
        vector<FallbackFont> fallback_views_;
        vector<const Font *> fallback_pointers_;
        FontStack stack_{};
        bool synthetic_bold_ = false;
        bool synthetic_italic_ = false;
    };

    /// The four faces a piece of rich text needs from one family. Each stack is complete (emoji and fallbacks attached).
    struct FontFamilyStacks {
        std::shared_ptr<const ResolvedFontStack> regular;
        std::shared_ptr<const ResolvedFontStack> bold;
        std::shared_ptr<const ResolvedFontStack> italic;
        std::shared_ptr<const ResolvedFontStack> bold_italic;
    };

    /// The engine's font service: finds the platform's fonts, knows the bundled ones, assigns fonts to roles and glyph groups, loads faces on
    /// demand (once, shared) and assembles fallback stacks. UI text, markdown and the text overlay all get their fonts from here.
    ///
    /// All methods are thread-safe. Fonts handed out stay alive for the life of the process, so the raw pointers the UI keeps stay valid.
    class FontManager {
      public:
        FontManager();
        ~FontManager();
        FontManager(const FontManager &) = delete;
        FontManager &operator=(const FontManager &) = delete;

        /// The process-wide manager every engine subsystem shares.
        [[nodiscard]] static FontManager &global();

        // -- Configuration ----------------------------------------------------------------------------------------------------------------

        void configure(FontSettings settings);
        [[nodiscard]] FontSettings settings() const;

        /// Overrides the families tried for `role` ahead of its defaults.
        void set_role_families(FontRole role, vector<string> families);
        /// Overrides the families tried to cover `group` (`{"Noto Sans Thai"}` for `GlyphGroup::Thai`, say).
        void set_group_families(GlyphGroup group, vector<string> families);

        /// Adds a font file (or every font of a directory) to the catalog; returns how many faces were added.
        usize register_font_path(const std::filesystem::path &path);
        /// Adds a font held in memory. `bytes` must stay valid for the life of the process (an `#embed`, a leaked buffer).
        usize register_font_bytes(std::span<const std::byte> bytes);

        /// Starts scanning the system's fonts on a background thread so the first text draw does not wait for it.
        void prewarm();

        // -- Enumeration ------------------------------------------------------------------------------------------------------------------

        /// Every font face available: the bundled fonts, the registered ones, and (unless disabled) the system's.
        [[nodiscard]] std::shared_ptr<const FontCatalog> catalog();
        /// Every family name, sorted.
        [[nodiscard]] vector<string> families();
        /// The directories scanned for fonts on this machine.
        [[nodiscard]] vector<string> search_directories();

        // -- Loading ----------------------------------------------------------------------------------------------------------------------

        /// Loads `face` once and shares it afterwards. For a variable font, `weight` (when nonzero) sets its `wght` axis.
        [[nodiscard]] TextExpected<std::shared_ptr<const Font>> load(const FontFaceInfo &face, u16 weight = 0);

        /// Finds `query.family` (a family name or a generic one such as `monospace`) and loads it.
        [[nodiscard]] TextExpected<std::shared_ptr<const Font>> load_family(const FontQuery &query);

        /// The face `query.family` names (an installed or registered family, spacing and case ignored, or a generic name such as `monospace`),
        /// nearest in style, or empty when nothing matches.
        [[nodiscard]] std::optional<FontFaceInfo> find_face(const FontQuery &query);

        /// The face the role resolves to for `query`'s style (its family is ignored), or empty when the role has no font here.
        [[nodiscard]] std::optional<FontFaceInfo> resolve(FontRole role, const FontQuery &query = {});

        /// The face that should draw glyphs of `group`, or empty when no installed font covers it.
        [[nodiscard]] std::optional<FontFaceInfo> resolve_group(GlyphGroup group, const FontQuery &query = {});

        /// The OpenType features `face` defines (loads it if needed); see `ResolvedFontStack::available_features`.
        [[nodiscard]] vector<OpenTypeFeature> features_of(const FontFaceInfo &face, const ustr &script = ustr{},
                                                          const ustr &language = ustr{});

        // -- Stacks -----------------------------------------------------------------------------------------------------------------------

        /// Assembles (and caches) a stack for `request`. Never fails while the bundled font is intact: the worst case is a stack of just the
        /// bundled Maple.
        [[nodiscard]] std::shared_ptr<const ResolvedFontStack> build_stack(const StackRequest &request);

        /// The stack engine font id 0 uses: bundled Maple, the system's colour emoji, and fallbacks for CJK, symbols and the other scripts.
        [[nodiscard]] std::shared_ptr<const ResolvedFontStack> default_ui_stack();

        /// Regular, bold, italic and bold-italic stacks of one family, for rich text.
        [[nodiscard]] FontFamilyStacks build_family(const StackRequest &request);

        /// The regional form of Han ideographs in effect.
        [[nodiscard]] CjkVariant cjk_variant() const;

      private:
        struct State;
        std::unique_ptr<State> state_;
    };

} // namespace SFT::Text
