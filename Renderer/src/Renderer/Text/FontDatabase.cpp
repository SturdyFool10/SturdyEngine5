#include <Renderer/Text/FontDatabase.hpp>

#include <Renderer/Text/FontCatalog.hpp>

namespace SFT::Text::Detail {

/// Returns a human-readable name for the supplied read value.
///
/// @param face `face` value used by the operation.
/// @param name_id Identifier of the target object or resource.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
UString read_name(hb_face_t *face, hb_ot_name_id_t name_id) {


            unsigned int probe_capacity = 0;
            const unsigned int full_length = hb_ot_name_get_utf8(face, name_id, HB_LANGUAGE_INVALID, &probe_capacity, nullptr);
            if (full_length == 0) {
                return {};
            }
            string text(full_length, '\0');
            unsigned int capacity = full_length + 1;
            text.resize(capacity);
            hb_ot_name_get_utf8(face, name_id, HB_LANGUAGE_INVALID, &capacity, text.data());
            text.resize(std::min(capacity, full_length));
            return UString{text};
        }

/// Reports whether ci holds for this `Detail`.
///
/// @param haystack `haystack` value used by the operation.
/// @param needle `needle` value used by the operation.
///
/// @return Returns `true` when the stated condition holds; otherwise returns `false`.
/// @note This function does not throw exceptions.
bool contains_ci(const ustr &haystack, const ustr &needle) noexcept {
            auto it = std::ranges::search(haystack.cpp_string_view(), needle.cpp_string_view(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            });
            return !it.empty();
        }

/// Performs the equals ci operation for `Detail` using the supplied arguments.
///
/// @param a `a` value used by the operation.
/// @param b `b` value used by the operation.
///
/// @return Returns the boolean result of the operation.
/// @note This function does not throw exceptions.
bool equals_ci(const ustr &a, const ustr &b) noexcept {
            return std::ranges::equal(a.cpp_string_view(), b.cpp_string_view(), [](char x, char y) {
                return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
            });
        }

/// Reports whether this `Detail` has font extension.
///
/// @param path Filesystem path identifying the target resource.
///
/// @return Returns `true` when the stated condition holds; otherwise returns `false`.
/// @note This function does not throw exceptions.
bool has_font_extension(const std::filesystem::path &path) noexcept {
            string extension = path.extension().string();
            std::ranges::transform(extension, extension.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            return extension == ".ttf" || extension == ".otf" || extension == ".ttc" || extension == ".otc";
        }

} // namespace SFT::Text::Detail

namespace SFT::Text {

/// Scans `search_directories` for fonts; see `scan_font_directories`.
vector<FontFaceInfo> discover_fonts(span<const string> search_directories) {
    return scan_font_directories(search_directories);
}

/// Performs the font database operation for `Text` using the supplied arguments.
///
/// @param faces `faces` value used by the operation.
///
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
FontDatabase::FontDatabase(vector<FontFaceInfo> faces) : faces_(std::move(faces)) {}

/// Creates a `Text` resource or value from the supplied parameters.
///
/// @param search_directories `search_directories` value used by the operation.
///
/// @return Returns the value produced by the operation.
/// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
[[nodiscard]] FontDatabase FontDatabase::create(span<const string> search_directories) {
            return FontDatabase(discover_fonts(search_directories));
        }

/// Returns the current or globally available faces value.
///
/// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
/// @note This function does not throw exceptions.
[[nodiscard]] span<const FontFaceInfo> FontDatabase::faces() const noexcept { return faces_; }

/// Finds the requested entry in the available state.
///
/// @param family `family` value used by the operation.
/// @param bold `bold` value used by the operation.
/// @param italic `italic` value used by the operation.
///
/// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
/// @note Normal inability to produce a value is represented by an empty optional.
[[nodiscard]] optional<string> FontDatabase::find(const ustr &family, bool bold, bool italic) const {
            const string wanted = normalize_family_name(family.cpp_string_view());
            const FontFaceInfo *best = nullptr;
            u32 best_distance = ~0u;
            for (const FontFaceInfo &face : faces_) {
                if (normalize_family_name(face.family.cpp_string()) != wanted &&
                    normalize_family_name(face.legacy_family.cpp_string()) != wanted) {
                    continue;
                }
                const u32 distance = style_distance(face, bold ? 700 : 400, italic, 100);
                if (distance < best_distance) {
                    best_distance = distance;
                    best = &face;
                }
            }
            if (best == nullptr) {
                return std::nullopt;
            }
            return best->file_path;
        }

} // namespace SFT::Text
