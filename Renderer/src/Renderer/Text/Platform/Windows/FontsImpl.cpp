#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <cstdlib>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>
#pragma endregion

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <Renderer/Text/PlatformFonts.hpp>

using std::string;
using std::vector;

namespace SFT::Text {

    namespace {

        string narrow(const wchar_t *wide, int length) {
            if (length <= 0) {
                return {};
            }
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, length, nullptr, 0, nullptr, nullptr);
            if (bytes <= 0) {
                return {};
            }
            string out(static_cast<usize>(bytes), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide, length, out.data(), bytes, nullptr, nullptr);
            return out;
        }

        /// The `Fonts` value names under `key`: Windows 10+ installs per-user fonts anywhere (often %LOCALAPPDATA%\...\Fonts, but a
        /// "Install for all users" font can live elsewhere), and the registry lists every font file by full path.
        void append_registered_font_directories(HKEY root, const wchar_t *subkey, vector<string> &out) {
            HKEY key = nullptr;
            if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
                return;
            }
            for (DWORD index = 0;; ++index) {
                wchar_t name[512];
                DWORD name_length = static_cast<DWORD>(std::size(name));
                BYTE data[2048];
                DWORD data_bytes = sizeof(data) - sizeof(wchar_t);
                DWORD type = 0;
                if (RegEnumValueW(key, index, name, &name_length, nullptr, &type, data, &data_bytes) != ERROR_SUCCESS) {
                    break;
                }
                if (type != REG_SZ || data_bytes < 2 * sizeof(wchar_t)) {
                    continue;
                }
                const wchar_t *path = reinterpret_cast<const wchar_t *>(data);
                // Only absolute entries name a directory of their own; the rest are file names under %WINDIR%\Fonts.
                if (path[1] != L':') {
                    continue;
                }
                const wchar_t *slash = wcsrchr(path, L'\\');
                if (slash != nullptr) {
                    out.push_back(narrow(path, static_cast<int>(slash - path)));
                }
            }
            RegCloseKey(key);
        }

    } // namespace

    vector<string> platform_font_directory_candidates() noexcept {
        try {
            vector<string> directories;
            if (const char *windir = std::getenv("WINDIR"); windir != nullptr && windir[0] != '\0') {
                directories.emplace_back(string(windir) + "\\Fonts");
            } else {
                directories.emplace_back("C:\\Windows\\Fonts");
            }
            if (const char *local_app_data = std::getenv("LOCALAPPDATA"); local_app_data != nullptr && local_app_data[0] != '\0') {
                directories.emplace_back(string(local_app_data) + "\\Microsoft\\Windows\\Fonts");
            }
            append_registered_font_directories(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", directories);
            append_registered_font_directories(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", directories);
            return directories;
        } catch (...) {
            return {"C:\\Windows\\Fonts"};
        }
    }

    std::span<const char *const> platform_font_families(PlatformFontKind kind) noexcept {
        static constexpr const char *system_ui[] = {"Segoe UI Variable", "Segoe UI", "Tahoma"};
        static constexpr const char *sans[] = {"Segoe UI", "Arial", "Tahoma", "Verdana"};
        static constexpr const char *serif[] = {"Cambria", "Times New Roman", "Georgia"};
        static constexpr const char *mono[] = {"Cascadia Mono", "Cascadia Code", "Consolas", "Lucida Console", "Courier New"};
        static constexpr const char *emoji[] = {"Segoe UI Emoji"};
        static constexpr const char *symbols[] = {"Segoe UI Symbol", "Segoe UI Historic", "MS Gothic"};
        static constexpr const char *math[] = {"Cambria Math", "Segoe UI Symbol"};
        static constexpr const char *cjk_sc[] = {"Microsoft YaHei UI", "Microsoft YaHei", "DengXian", "SimSun", "SimHei"};
        static constexpr const char *cjk_tc[] = {"Microsoft JhengHei UI", "Microsoft JhengHei", "PMingLiU", "MingLiU"};
        static constexpr const char *cjk_jp[] = {"Yu Gothic UI", "Yu Gothic", "Meiryo UI", "Meiryo", "MS Gothic", "MS PGothic"};
        static constexpr const char *cjk_kr[] = {"Malgun Gothic", "Gulim", "Batang", "Dotum"};
        switch (kind) {
        case PlatformFontKind::SystemUi: return system_ui;
        case PlatformFontKind::Sans: return sans;
        case PlatformFontKind::Serif: return serif;
        case PlatformFontKind::Mono: return mono;
        case PlatformFontKind::Emoji: return emoji;
        case PlatformFontKind::Symbols: return symbols;
        case PlatformFontKind::Math: return math;
        case PlatformFontKind::CjkSimplified: return cjk_sc;
        case PlatformFontKind::CjkTraditional: return cjk_tc;
        case PlatformFontKind::CjkJapanese: return cjk_jp;
        case PlatformFontKind::CjkKorean: return cjk_kr;
        case PlatformFontKind::Count: break;
        }
        return {};
    }

    string platform_locale_tag() {
        wchar_t name[LOCALE_NAME_MAX_LENGTH];
        const int length = GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH);
        return length > 1 ? narrow(name, length - 1) : string{};
    }

} // namespace SFT::Text
