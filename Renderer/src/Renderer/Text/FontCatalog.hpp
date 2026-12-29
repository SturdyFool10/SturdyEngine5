#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#pragma endregion

#include <Renderer/Text/FontDatabase.hpp>
#include <Renderer/Text/GlyphGroup.hpp>
#include <Renderer/Text/PlatformFonts.hpp>

namespace SFT::Text {

    /// Lower-cases `name` and drops spaces, hyphens, underscores and dots, so "Noto Sans CJK SC", "NotoSansCJKSC" and "noto-sans-cjk-sc" are the
    /// same family.
    [[nodiscard]] string normalize_family_name(std::string_view name);

    /// What a caller wants out of a family: the closest face by weight, slant and width is chosen.
    struct FontQuery {
        string family;
        /// CSS weight (400 regular, 700 bold).
        u16 weight = 400;
        bool italic = false;
        /// Percent of normal width (100 normal, 75 condensed, 125 expanded).
        u16 width = 100;
    };

    /// How far `face` is from the requested style, 0 for an exact match. Weight dominates, then slant, then width.
    [[nodiscard]] u32 style_distance(const FontFaceInfo &face, u16 weight, bool italic, u16 width) noexcept;

    /// Reads every face of one font file (a collection yields one record per face). Memory-mapped, so a 20 MB CJK font costs only the pages
    /// of its tables. Files that are not fonts yield nothing.
    [[nodiscard]] vector<FontFaceInfo> read_font_file(const std::filesystem::path &path);

    /// Reads every face of a font held in memory (`bytes` must outlive the records, which keep the span in `embedded`).
    [[nodiscard]] vector<FontFaceInfo> read_font_memory(std::span<const std::byte> bytes);

    /// Recursively scans `directories` for `.ttf`/`.otf`/`.ttc`/`.otc` files and reads them across several threads. Directories that do not
    /// exist are skipped; a font reachable twice (symlinks) is read once. The result is sorted by family, then weight, then slant.
    [[nodiscard]] vector<FontFaceInfo> scan_font_directories(std::span<const string> directories);

    /// An immutable index over a set of faces: enumeration, matching by family and style, and "which font draws this?" by coverage.
    class FontCatalog {
      public:
        FontCatalog() = default;
        explicit FontCatalog(vector<FontFaceInfo> faces);

        /// Scans `directories`.
        [[nodiscard]] static FontCatalog scan(std::span<const string> directories);

        /// The machine's installed fonts (every directory of `font_search_directories()`, plus the application's own `Fonts` directories).
        /// Scanned on first use, once per process, and safe to call from any thread; later calls are free. The scan can take a few hundred
        /// milliseconds on a machine with many fonts: `FontManager::prewarm` does it in the background.
        [[nodiscard]] static const FontCatalog &system();

        /// Directories holding fonts that ship with the application: `Fonts` beside the executable and in the working directory.
        [[nodiscard]] static vector<string> application_font_directories();

        [[nodiscard]] std::span<const FontFaceInfo> faces() const noexcept { return faces_; }
        [[nodiscard]] bool empty() const noexcept { return faces_.empty(); }

        /// Every distinct family name, sorted case-insensitively.
        [[nodiscard]] vector<string> families() const;

        /// The faces of one family (typographic or legacy name; spacing and case ignored), in weight order.
        [[nodiscard]] vector<const FontFaceInfo *> faces_of(std::string_view family) const;

        /// The face of `query.family` closest to the requested style, or null when no such family is installed.
        [[nodiscard]] const FontFaceInfo *match(const FontQuery &query) const;

        /// The first of `families` the catalog has, matched against `query`'s style.
        [[nodiscard]] const FontFaceInfo *match_first(std::span<const string> families, const FontQuery &query) const;
        [[nodiscard]] const FontFaceInfo *match_first(std::span<const char *const> families, const FontQuery &query) const;

        /// The best face that covers at least `min_coverage` of `group`: the highest coverage, nearest in style to `query`, preferring `prefer_mono`
        /// matches. Null when nothing qualifies. `exclude` skips faces already chosen.
        [[nodiscard]] const FontFaceInfo *best_for_group(GlyphGroup group, const FontQuery &query, f32 min_coverage = 0.6f,
                                                         bool prefer_mono = false, bool require_color = false) const;

        /// The nearest-in-style face with a glyph for `codepoint`, or null.
        [[nodiscard]] const FontFaceInfo *best_for_codepoint(char32_t codepoint, const FontQuery &query) const;

        /// Backwards-compatible lookup by family and flags (what `FontDatabase::find` returns).
        [[nodiscard]] const FontFaceInfo *find(const ustr &family, bool bold, bool italic) const;

      private:
        void index();

        vector<FontFaceInfo> faces_;
        /// Indices into `faces_` by normalized family (typographic and legacy), sorted by key for binary search.
        vector<std::pair<string, u32>> by_family_;
    };

} // namespace SFT::Text
