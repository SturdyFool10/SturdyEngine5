#include <Renderer/Text/FontCatalog.hpp>

#pragma region Imports
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_set>
#pragma endregion

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace SFT::Text {

    namespace fs = std::filesystem;

    namespace {

        char lower_ascii(char c) noexcept { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

        u16 be16(const char *p) noexcept {
            return static_cast<u16>((static_cast<u8>(p[0]) << 8) | static_cast<u8>(p[1]));
        }

        u32 be32(const char *p) noexcept {
            return (static_cast<u32>(static_cast<u8>(p[0])) << 24) | (static_cast<u32>(static_cast<u8>(p[1])) << 16) |
                   (static_cast<u32>(static_cast<u8>(p[2])) << 8) | static_cast<u32>(static_cast<u8>(p[3]));
        }

        /// A sfnt table's bytes, held until the end of the scope.
        class TableView {
          public:
            TableView(hb_face_t *face, hb_tag_t tag) : blob_(hb_face_reference_table(face, tag)) {
                unsigned int length = 0;
                data_ = hb_blob_get_data(blob_, &length);
                length_ = length;
            }
            ~TableView() { hb_blob_destroy(blob_); }
            TableView(const TableView &) = delete;
            TableView &operator=(const TableView &) = delete;

            [[nodiscard]] bool has(usize offset, usize bytes) const noexcept { return data_ != nullptr && offset + bytes <= length_; }
            [[nodiscard]] const char *at(usize offset) const noexcept { return data_ + offset; }

          private:
            hb_blob_t *blob_ = nullptr;
            const char *data_ = nullptr;
            usize length_ = 0;
        };

        u16 width_percent_from_class(u16 width_class) noexcept {
            static constexpr u16 table[] = {50, 63, 75, 88, 100, 113, 125, 150, 200};
            return width_class >= 1 && width_class <= 9 ? table[width_class - 1] : 100;
        }

        bool name_has(const string &haystack, const char *needle) {
            auto it = std::ranges::search(haystack, std::string_view{needle}, [](char a, char b) { return lower_ascii(a) == lower_ascii(b); });
            return !it.empty();
        }

        /// Everything a catalog records about one face, or nothing for a face that is not usable.
        std::optional<FontFaceInfo> read_face(hb_blob_t *blob, unsigned int index) {
            hb_face_t *face = hb_face_create(blob, index);
            if (face == nullptr || face == hb_face_get_empty()) {
                if (face != nullptr) {
                    hb_face_destroy(face);
                }
                return std::nullopt;
            }
            struct FaceGuard {
                hb_face_t *face;
                ~FaceGuard() { hb_face_destroy(face); }
            } guard{face};
            if (hb_face_get_glyph_count(face) == 0 || hb_face_get_upem(face) == 0) {
                return std::nullopt;
            }

            UString legacy_family = Detail::read_name(face, HB_OT_NAME_ID_FONT_FAMILY);
            UString typographic_family = Detail::read_name(face, HB_OT_NAME_ID_TYPOGRAPHIC_FAMILY);
            UString subfamily = Detail::read_name(face, HB_OT_NAME_ID_TYPOGRAPHIC_SUBFAMILY);
            if (subfamily.empty()) {
                subfamily = Detail::read_name(face, HB_OT_NAME_ID_FONT_SUBFAMILY);
            }
            if (legacy_family.empty() && typographic_family.empty()) {
                return std::nullopt;
            }

            FontFaceInfo info;
            if (typographic_family.empty() || typographic_family.cpp_string() == legacy_family.cpp_string()) {
                info.family = legacy_family.empty() ? std::move(typographic_family) : std::move(legacy_family);
            } else {
                info.family = std::move(typographic_family);
                info.legacy_family = std::move(legacy_family);
            }
            info.subfamily = std::move(subfamily);
            info.post_script_name = Detail::read_name(face, HB_OT_NAME_ID_POSTSCRIPT_NAME).cpp_string();
            info.face_index = index;

            const string style_name = info.subfamily.cpp_string();
            bool bold_flag = name_has(style_name, "bold") || name_has(style_name, "black") || name_has(style_name, "heavy");
            bool italic_flag = name_has(style_name, "italic") || name_has(style_name, "oblique");

            u16 weight = 0;
            u16 width = 100;
            if (TableView os2{face, HB_TAG('O', 'S', '/', '2')}; os2.has(0, 8)) {
                weight = be16(os2.at(4));
                width = width_percent_from_class(be16(os2.at(6)));
                if (os2.has(62, 2)) {
                    const u16 selection = be16(os2.at(62));
                    italic_flag = italic_flag || (selection & 0x01) != 0 || (selection & 0x200) != 0;
                    bold_flag = bold_flag || (selection & 0x20) != 0;
                }
            }
            if (weight == 0) {
                if (TableView head{face, HB_TAG('h', 'e', 'a', 'd')}; head.has(44, 2)) {
                    const u16 mac_style = be16(head.at(44));
                    bold_flag = bold_flag || (mac_style & 0x01) != 0;
                    italic_flag = italic_flag || (mac_style & 0x02) != 0;
                }
                weight = bold_flag ? 700 : 400;
            }
            if (weight < 10) {
                weight = static_cast<u16>(weight * 100);
            }
            info.weight = std::clamp<u16>(weight, 100, 900);
            info.width = width;
            info.bold = bold_flag || info.weight >= 600;
            info.italic = italic_flag;

            if (TableView post{face, HB_TAG('p', 'o', 's', 't')}; post.has(12, 4)) {
                info.monospace = be32(post.at(12)) != 0;
            }
            info.color = hb_ot_color_has_layers(face) || hb_ot_color_has_png(face);
            info.variable = hb_ot_var_has_data(face);
            if (info.variable) {
                const unsigned int axis_count = hb_ot_var_get_axis_count(face);
                std::vector<hb_ot_var_axis_info_t> axes(axis_count);
                unsigned int returned = axis_count;
                hb_ot_var_get_axis_infos(face, 0, &returned, axes.data());
                for (unsigned int i = 0; i < returned; ++i) {
                    if (axes[i].tag == HB_TAG('w', 'g', 'h', 't')) {
                        info.weight_min = static_cast<u16>(std::clamp(axes[i].min_value, 1.0f, 1000.0f));
                        info.weight_max = static_cast<u16>(std::clamp(axes[i].max_value, 1.0f, 1000.0f));
                    }
                }
            }

            hb_set_t *unicodes = hb_set_create();
            hb_face_collect_unicodes(face, unicodes);
            std::vector<CodepointRange> ranges;
            hb_codepoint_t first = HB_SET_VALUE_INVALID;
            hb_codepoint_t last = HB_SET_VALUE_INVALID;
            while (hb_set_next_range(unicodes, &first, &last)) {
                ranges.push_back(CodepointRange{static_cast<char32_t>(first), static_cast<char32_t>(last)});
            }
            hb_set_destroy(unicodes);
            info.coverage = std::make_shared<const FontCoverage>(std::move(ranges));
            return info;
        }

        /// Every face in `blob`.
        void read_faces(hb_blob_t *blob, vector<FontFaceInfo> &out) {
            const unsigned int count = hb_face_count(blob);
            for (unsigned int i = 0; i < count; ++i) {
                if (std::optional<FontFaceInfo> face = read_face(blob, i)) {
                    out.push_back(std::move(*face));
                }
            }
        }

        void sort_faces(vector<FontFaceInfo> &faces) {
            std::ranges::stable_sort(faces, [](const FontFaceInfo &a, const FontFaceInfo &b) {
                const string family_a = normalize_family_name(a.family.cpp_string());
                const string family_b = normalize_family_name(b.family.cpp_string());
                if (family_a != family_b) {
                    return family_a < family_b;
                }
                if (a.weight != b.weight) {
                    return a.weight < b.weight;
                }
                if (a.italic != b.italic) {
                    return !a.italic;
                }
                if (a.file_path != b.file_path) {
                    return a.file_path < b.file_path;
                }
                return a.face_index < b.face_index;
            });
        }

        std::string trim(std::string text) {
            const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
            while (!text.empty() && space(static_cast<unsigned char>(text.back()))) {
                text.pop_back();
            }
            usize start = 0;
            while (start < text.size() && space(static_cast<unsigned char>(text[start]))) {
                ++start;
            }
            return text.substr(start);
        }

        std::string home_directory() {
            if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
                return home;
            }
            if (const char *profile = std::getenv("USERPROFILE"); profile != nullptr && profile[0] != '\0') {
                return profile;
            }
            return {};
        }

        std::string read_text_file(const fs::path &path) {
            std::ifstream stream(path, std::ios::binary);
            if (!stream) {
                return {};
            }
            std::ostringstream text;
            text << stream.rdbuf();
            return text.str();
        }

        /// The `<dir>` elements of one fontconfig file's text.
        void collect_fontconfig_dirs(const std::string &text, vector<string> &out) {
            for (usize at = text.find("<dir"); at != std::string::npos; at = text.find("<dir", at + 4)) {
                const usize after = at + 4;
                if (after >= text.size() || (text[after] != '>' && !std::isspace(static_cast<unsigned char>(text[after])))) {
                    continue; // `<dirs>` or similar, not `<dir>`
                }
                const usize tag_end = text.find('>', after);
                const usize close = tag_end == std::string::npos ? std::string::npos : text.find("</dir>", tag_end);
                if (close == std::string::npos) {
                    break;
                }
                const std::string attributes = text.substr(after, tag_end - after);
                std::string path = trim(text.substr(tag_end + 1, close - tag_end - 1));
                at = close;
                if (path.empty()) {
                    continue;
                }
                const bool xdg_prefix = attributes.find("\"xdg\"") != std::string::npos;
                const bool other_prefix = attributes.find("prefix=") != std::string::npos && !xdg_prefix &&
                                          attributes.find("\"default\"") == std::string::npos;
                if (other_prefix) {
                    continue; // `cwd` / `relative` depend on where the config file was read from
                }
                if (xdg_prefix) {
                    const char *data_home = std::getenv("XDG_DATA_HOME");
                    const std::string base = data_home != nullptr && data_home[0] != '\0' ? std::string{data_home} : home_directory() + "/.local/share";
                    out.push_back(base + "/" + path);
                } else if (path.front() == '~') {
                    out.push_back(home_directory() + path.substr(1));
                } else {
                    out.push_back(std::move(path));
                }
            }
        }

    } // namespace

    string normalize_family_name(std::string_view name) {
        string out;
        out.reserve(name.size());
        for (const char c : name) {
            if (c == ' ' || c == '-' || c == '_' || c == '.' || c == '\t') {
                continue;
            }
            out.push_back(lower_ascii(c));
        }
        return out;
    }

    string FontFaceInfo::key() const {
        if (!embedded.empty()) {
            return "embedded:" + family.cpp_string() + "/" + subfamily.cpp_string() + "#" + std::to_string(face_index);
        }
        return file_path + "#" + std::to_string(face_index);
    }

    u32 style_distance(const FontFaceInfo &face, u16 weight, bool italic, u16 width) noexcept {
        u32 distance = 0;
        if (face.weight_max != 0 && weight >= face.weight_min && weight <= face.weight_max) {
            // A variable face reaches this weight exactly.
        } else {
            const i32 face_weight = face.weight_max != 0 ? std::clamp<i32>(weight, face.weight_min, face.weight_max) : face.weight;
            distance += static_cast<u32>(std::abs(static_cast<i32>(weight) - face_weight));
        }
        if (face.italic != italic) {
            distance += 1000;
        }
        distance += 2 * static_cast<u32>(std::abs(static_cast<i32>(width) - static_cast<i32>(face.width)));
        return distance;
    }

    vector<FontFaceInfo> read_font_file(const fs::path &path) {
        vector<FontFaceInfo> faces;
        const std::string native = path.string();
        hb_blob_t *blob = hb_blob_create_from_file_or_fail(native.c_str());
        if (blob == nullptr) {
            return faces;
        }
        read_faces(blob, faces);
        hb_blob_destroy(blob);
        for (FontFaceInfo &face : faces) {
            face.file_path = native;
        }
        return faces;
    }

    vector<FontFaceInfo> read_font_memory(std::span<const std::byte> bytes) {
        vector<FontFaceInfo> faces;
        if (bytes.empty()) {
            return faces;
        }
        hb_blob_t *blob = hb_blob_create(reinterpret_cast<const char *>(bytes.data()), static_cast<unsigned int>(bytes.size()),
                                         HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        read_faces(blob, faces);
        hb_blob_destroy(blob);
        for (FontFaceInfo &face : faces) {
            face.embedded = bytes;
        }
        return faces;
    }

    vector<FontFaceInfo> scan_font_directories(std::span<const string> directories) {
        vector<fs::path> files;
        std::unordered_set<string> seen;
        constexpr int max_depth = 10;
        for (const string &directory : directories) {
            std::error_code error;
            if (directory.empty() || !fs::is_directory(directory, error)) {
                continue;
            }
            fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied | fs::directory_options::follow_directory_symlink,
                                                error);
            for (const fs::recursive_directory_iterator end; !error && it != end; it.increment(error)) {
                if (it.depth() >= max_depth) {
                    it.disable_recursion_pending();
                }
                std::error_code entry_error;
                if (!it->is_regular_file(entry_error) || !Detail::has_font_extension(it->path())) {
                    continue;
                }
                // The same file reached through two directories or a symlink is one font.
                const fs::path canonical = fs::weakly_canonical(it->path(), entry_error);
                if (seen.insert((entry_error ? it->path() : canonical).string()).second) {
                    files.push_back(it->path());
                }
            }
        }

        vector<vector<FontFaceInfo>> per_file(files.size());
        std::atomic<usize> next{0};
        const auto work = [&] {
            for (usize i = next.fetch_add(1); i < files.size(); i = next.fetch_add(1)) {
                try {
                    per_file[i] = read_font_file(files[i]);
                } catch (...) {
                    per_file[i].clear(); // a font that breaks the reader is skipped, not fatal to the scan
                }
            }
        };
        const usize hardware = std::max<usize>(1, std::thread::hardware_concurrency());
        const usize workers = std::min<usize>({hardware > 2 ? hardware - 2 : 1, 8, std::max<usize>(files.size(), 1)});
        {
            vector<std::jthread> threads;
            for (usize i = 1; i < workers; ++i) {
                threads.emplace_back(work);
            }
            work();
        }

        vector<FontFaceInfo> faces;
        for (vector<FontFaceInfo> &file_faces : per_file) {
            for (FontFaceInfo &face : file_faces) {
                faces.push_back(std::move(face));
            }
        }
        sort_faces(faces);
        return faces;
    }

    vector<string> fontconfig_directories(std::string_view fonts_conf_path) {
        vector<string> directories;
        const fs::path conf{string{fonts_conf_path}};
        std::error_code error;
        if (!fs::exists(conf, error)) {
            return directories;
        }
        collect_fontconfig_dirs(read_text_file(conf), directories);
        const fs::path conf_d = conf.parent_path() / "conf.d";
        if (fs::is_directory(conf_d, error)) {
            vector<fs::path> snippets;
            for (const auto &entry : fs::directory_iterator(conf_d, fs::directory_options::skip_permission_denied, error)) {
                if (entry.path().extension() == ".conf") {
                    snippets.push_back(entry.path());
                }
            }
            std::ranges::sort(snippets);
            for (const fs::path &snippet : snippets) {
                collect_fontconfig_dirs(read_text_file(snippet), directories);
            }
        }
        return directories;
    }

    vector<string> font_search_directories() noexcept {
        try {
            vector<string> result;
            std::set<string> seen;
            for (string &directory : platform_font_directory_candidates()) {
                std::error_code error;
                if (directory.empty() || !fs::is_directory(directory, error)) {
                    continue;
                }
                if (seen.insert(fs::weakly_canonical(directory, error).string()).second) {
                    result.push_back(std::move(directory));
                }
            }
            return result;
        } catch (...) {
            return {};
        }
    }

    // -- FontCatalog -------------------------------------------------------------------------------------------------------------------

    FontCatalog::FontCatalog(vector<FontFaceInfo> faces) : faces_(std::move(faces)) {
        sort_faces(faces_);
        index();
    }

    FontCatalog FontCatalog::scan(std::span<const string> directories) { return FontCatalog(scan_font_directories(directories)); }

    void FontCatalog::index() {
        by_family_.clear();
        by_family_.reserve(faces_.size() * 2);
        for (u32 i = 0; i < faces_.size(); ++i) {
            by_family_.emplace_back(normalize_family_name(faces_[i].family.cpp_string()), i);
            if (!faces_[i].legacy_family.empty()) {
                by_family_.emplace_back(normalize_family_name(faces_[i].legacy_family.cpp_string()), i);
            }
        }
        std::ranges::sort(by_family_);
    }

    vector<string> FontCatalog::application_font_directories() {
        vector<string> directories;
        std::error_code error;
        fs::path executable;
#if defined(_WIN32)
        wchar_t buffer[MAX_PATH * 4];
        const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
        if (length > 0 && length < std::size(buffer)) {
            executable = fs::path(std::wstring(buffer, length));
        }
#elif defined(__APPLE__)
        char buffer[4096];
        uint32_t size = sizeof(buffer);
        if (_NSGetExecutablePath(buffer, &size) == 0) {
            executable = buffer;
        }
#else
        for (const char *link : {"/proc/self/exe", "/proc/curproc/file"}) {
            executable = fs::read_symlink(link, error);
            if (!executable.empty()) {
                break;
            }
        }
#endif
        if (!executable.empty()) {
            const fs::path beside = executable.parent_path() / "Fonts";
            if (fs::is_directory(beside, error)) {
                directories.push_back(beside.string());
            }
        }
        const fs::path working = fs::current_path(error) / "Fonts";
        if (fs::is_directory(working, error) && std::ranges::find(directories, working.string()) == directories.end()) {
            directories.push_back(working.string());
        }
        return directories;
    }

    const FontCatalog &FontCatalog::system() {
        static const FontCatalog catalog = [] {
            vector<string> directories;
            const char *only_bundled = std::getenv("STURDY_NO_SYSTEM_FONTS");
            if (only_bundled == nullptr || only_bundled[0] == '\0' || only_bundled[0] == '0') {
                directories = font_search_directories();
            }
            for (string &directory : application_font_directories()) {
                directories.push_back(std::move(directory));
            }
            // `STURDY_FONT_DIRS`: extra directories, separated like PATH (':' or ';' on Windows).
            if (const char *extra = std::getenv("STURDY_FONT_DIRS"); extra != nullptr && extra[0] != '\0') {
#if defined(_WIN32)
                constexpr char separator = ';';
#else
                constexpr char separator = ':';
#endif
                const std::string list = extra;
                for (usize start = 0; start <= list.size();) {
                    usize end = list.find(separator, start);
                    if (end == std::string::npos) {
                        end = list.size();
                    }
                    if (end > start) {
                        directories.push_back(list.substr(start, end - start));
                    }
                    start = end + 1;
                }
            }
            return FontCatalog::scan(directories);
        }();
        return catalog;
    }

    vector<string> FontCatalog::families() const {
        vector<std::pair<string, string>> unique; // normalized, display
        for (const FontFaceInfo &face : faces_) {
            unique.emplace_back(normalize_family_name(face.family.cpp_string()), face.family.cpp_string());
        }
        std::ranges::sort(unique);
        unique.erase(std::ranges::unique(unique, {}, &std::pair<string, string>::first).begin(), unique.end());
        vector<string> out;
        out.reserve(unique.size());
        for (auto &entry : unique) {
            out.push_back(std::move(entry.second));
        }
        return out;
    }

    vector<const FontFaceInfo *> FontCatalog::faces_of(std::string_view family) const {
        vector<const FontFaceInfo *> out;
        const string key = normalize_family_name(family);
        auto it = std::ranges::lower_bound(by_family_, key, {}, &std::pair<string, u32>::first);
        u32 last_index = ~0u;
        for (; it != by_family_.end() && it->first == key; ++it) {
            if (it->second != last_index) {
                out.push_back(&faces_[it->second]);
                last_index = it->second;
            }
        }
        std::ranges::stable_sort(out, [](const FontFaceInfo *a, const FontFaceInfo *b) { return a->weight < b->weight; });
        return out;
    }

    const FontFaceInfo *FontCatalog::match(const FontQuery &query) const {
        const FontFaceInfo *best = nullptr;
        u32 best_distance = ~0u;
        for (const FontFaceInfo *face : faces_of(query.family)) {
            const u32 distance = style_distance(*face, query.weight, query.italic, query.width);
            if (distance < best_distance) {
                best_distance = distance;
                best = face;
            }
        }
        return best;
    }

    const FontFaceInfo *FontCatalog::match_first(std::span<const string> families, const FontQuery &query) const {
        for (const string &family : families) {
            FontQuery named = query;
            named.family = family;
            if (const FontFaceInfo *face = match(named)) {
                return face;
            }
        }
        return nullptr;
    }

    const FontFaceInfo *FontCatalog::match_first(std::span<const char *const> families, const FontQuery &query) const {
        for (const char *family : families) {
            FontQuery named = query;
            named.family = family;
            if (const FontFaceInfo *face = match(named)) {
                return face;
            }
        }
        return nullptr;
    }

    const FontFaceInfo *FontCatalog::best_for_group(GlyphGroup group, const FontQuery &query, f32 min_coverage, bool prefer_mono,
                                                    bool require_color) const {
        const FontFaceInfo *best = nullptr;
        f32 best_score = -1.0e9f;
        for (const FontFaceInfo &face : faces_) {
            if (face.coverage == nullptr || (require_color && !face.color)) {
                continue;
            }
            const f32 fraction = face.coverage->fraction_of(group);
            if (fraction < min_coverage) {
                continue;
            }
            const f32 distance = static_cast<f32>(std::min<u32>(style_distance(face, query.weight, query.italic, query.width), 2000));
            const f32 score = fraction * 100.0f - distance / 20.0f + (face.monospace == prefer_mono ? 5.0f : 0.0f);
            if (score > best_score) {
                best_score = score;
                best = &face;
            }
        }
        return best;
    }

    const FontFaceInfo *FontCatalog::best_for_codepoint(char32_t codepoint, const FontQuery &query) const {
        const FontFaceInfo *best = nullptr;
        u32 best_distance = ~0u;
        for (const FontFaceInfo &face : faces_) {
            if (face.coverage == nullptr || !face.coverage->contains(codepoint)) {
                continue;
            }
            const u32 distance = style_distance(face, query.weight, query.italic, query.width);
            if (distance < best_distance) {
                best_distance = distance;
                best = &face;
            }
        }
        return best;
    }

    const FontFaceInfo *FontCatalog::find(const ustr &family, bool bold, bool italic) const {
        return match(FontQuery{.family = string{family.cpp_string_view()}, .weight = static_cast<u16>(bold ? 700 : 400), .italic = italic});
    }

} // namespace SFT::Text
