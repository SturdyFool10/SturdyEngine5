#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <hb-ot.h>
#include <hb.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#pragma endregion

#include <Renderer/Text/Error.hpp>
#include <Renderer/Text/Font.hpp>
#include <Renderer/Text/GlyphGroup.hpp>

using std::optional;
using std::span;
using std::string;
using std::vector;

namespace SFT::Text {


    struct FontFaceInfo {
        /// The typographic family (name ID 16) when the font has one -- "Noto Sans CJK SC" for its Medium face -- else the legacy family.
        UString family;
        UString subfamily;
        bool bold = false;
        bool italic = false;
        string file_path;
        /// The face within `file_path` (a `.ttc`/`.otc` collection holds several; 0 for a single-face file).
        unsigned int face_index = 0;

        /// The legacy family (name ID 1), which for a weight other than regular/bold is the family plus the weight ("Noto Sans CJK SC Medium").
        /// Empty when it equals `family`.
        UString legacy_family;
        string post_script_name;
        /// CSS-style weight, 100 (thin) to 900 (black); 400 regular, 700 bold.
        u16 weight = 400;
        /// Width as a percentage of normal (OS/2 usWidthClass: 50 ultra-condensed .. 200 ultra-expanded).
        u16 width = 100;
        /// Every glyph has the same advance (the `post` table's fixed-pitch flag).
        bool monospace = false;
        /// Has colour glyphs (layered `COLR` or bitmap `CBDT`/`sbix`), the mark of an emoji font.
        bool color = false;
        bool variable = false;
        /// For a variable font with a `wght` axis, the weights it can be set to (so one face serves regular through black); 0 otherwise.
        u16 weight_min = 0;
        u16 weight_max = 0;
        /// Code points the face has glyphs for; shared by copies of this record.
        std::shared_ptr<const FontCoverage> coverage;
        /// A font compiled into the program rather than a file: `file_path` is empty and this holds the bytes (static storage).
        std::span<const std::byte> embedded{};

        /// A key unique to this face, usable for caching and de-duplicating.
        [[nodiscard]] string key() const;
    };

    namespace Detail {

        /// Returns a human-readable name for the supplied read value.
        ///
        /// @param face `face` value used by the operation.
        /// @param name_id Identifier of the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] UString read_name(hb_face_t *face, hb_ot_name_id_t name_id);

        /// Reports whether ci holds.
        ///
        /// @param haystack `haystack` value used by the operation.
        /// @param needle `needle` value used by the operation.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool contains_ci(const ustr &haystack, const ustr &needle) noexcept;

        /// Performs the equals ci operation using the supplied arguments.
        ///
        /// @param a `a` value used by the operation.
        /// @param b `b` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool equals_ci(const ustr &a, const ustr &b) noexcept;

        /// Reports whether font extension is available.
        ///
        /// @param path Filesystem path identifying the target resource.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool has_font_extension(const std::filesystem::path &path) noexcept;

    } // namespace Detail


    /// Performs the discover fonts operation using the supplied arguments.
    ///
    /// @param search_directories `search_directories` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] vector<FontFaceInfo> discover_fonts(span<const string> search_directories);


    class FontDatabase {
      public:
        /// Constructs a `FontDatabase` in its default state.
        ///
        /// @note This function does not throw exceptions.
        FontDatabase() noexcept = default;
        /// Constructs a `FontDatabase` from the supplied initialization values.
        ///
        /// @param faces `faces` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        explicit FontDatabase(vector<FontFaceInfo> faces);

        /// Creates a `FontDatabase` resource or value from the supplied parameters.
        ///
        /// @param search_directories `search_directories` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static FontDatabase create(span<const string> search_directories);

        /// Returns the current or globally available faces value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note This function does not throw exceptions.
        [[nodiscard]] span<const FontFaceInfo> faces() const noexcept;


        /// Finds the requested entry in the available state.
        ///
        /// @param family `family` value used by the operation.
        /// @param bold `bold` value used by the operation.
        /// @param italic `italic` value used by the operation.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        [[nodiscard]] optional<string> find(const ustr &family, bool bold = false, bool italic = false) const;

      private:
        vector<FontFaceInfo> faces_;
    };


} // namespace SFT::Text
