#include <Engine/PluginManifest.hpp>

#include <Reflection/Json.hpp>

#include <charconv>
#include <fstream>
#include <sstream>

namespace SFT::Engine {

    namespace {

        using Reflection::Value;

        std::unexpected<PluginManifestError> fail(std::string message) {
            return std::unexpected(PluginManifestError{std::move(message)});
        }

        std::string text_of(const Value &v) {
            return std::string{v.as_string().cpp_string_view()};
        }

        /// Reads an optional string member; false when it is present but not a string.
        bool read_string(const Value &object, std::string_view key, std::string &out, std::string &problem) {
            const Value *member = object.find(key);
            if (member == nullptr) {
                return true;
            }
            if (!member->is_string()) {
                problem = "\"" + std::string{key} + "\" must be a string";
                return false;
            }
            out = text_of(*member);
            return true;
        }

        bool parse_abi(std::string_view text, Foundation::u32 &major, Foundation::u32 &minor) {
            const auto dot = text.find('.');
            if (dot == std::string_view::npos) {
                return false;
            }
            const auto number = [](std::string_view s, Foundation::u32 &out) {
                if (s.empty()) {
                    return false;
                }
                const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), out);
                return error == std::errc{} && end == s.data() + s.size();
            };
            return number(text.substr(0, dot), major) && number(text.substr(dot + 1), minor);
        }

    } // namespace

    std::string plugin_platform_key() {
#if defined(_WIN32)
        const char *os = "windows";
#elif defined(__APPLE__)
        const char *os = "macos";
#elif defined(__FreeBSD__)
        const char *os = "freebsd";
#else
        const char *os = "linux";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
        const char *arch = "aarch64";
#else
        const char *arch = "x86_64";
#endif
        return std::string{os} + "-" + arch;
    }

    std::expected<PluginManifest, PluginManifestError> parse_plugin_manifest(std::string_view text, const std::filesystem::path &directory) {
        auto parsed = Reflection::parse_json(text);
        if (!parsed) {
            return fail("manifest is not valid JSON: " + std::string{parsed.error().message.cpp_string_view()} + " (at byte " + std::to_string(parsed.error().offset) + ")");
        }
        const Value &root = *parsed;
        if (!root.is_object()) {
            return fail("manifest must be a JSON object");
        }
        PluginManifest manifest;
        manifest.directory = directory;
        std::string problem;
        if (const Value *format = root.find("format")) {
            if (!format->is_int() || format->as_int() != 1) {
                return fail("unsupported manifest format (this engine reads format 1)");
            }
        }
        if (!read_string(root, "name", manifest.name, problem) || !read_string(root, "language", manifest.language, problem) ||
            !read_string(root, "version", manifest.version, problem) || !read_string(root, "description", manifest.description, problem)) {
            return fail(problem);
        }
        if (manifest.name.empty()) {
            return fail("manifest needs a non-empty \"name\"");
        }
        if (const Value *abi = root.find("abi")) {
            if (!abi->is_string() || !parse_abi(text_of(*abi), manifest.abi_major, manifest.abi_minor)) {
                return fail("\"abi\" must be a string like \"0.57\"");
            }
        }
        const Value *library = root.find("library");
        if (library == nullptr) {
            return fail("manifest needs a \"library\" object (platform key to file)");
        }
        if (library->is_string()) { // shorthand: one file for every platform
            manifest.libraries["default"] = text_of(*library);
        } else if (library->is_object()) {
            for (Foundation::usize i = 0; i < library->size(); ++i) {
                if (!library->value_at(i).is_string()) {
                    return fail("\"library\" entries must be strings (\"" + std::string{library->key_at(i).cpp_string_view()} + "\" is not)");
                }
                manifest.libraries[std::string{library->key_at(i).cpp_string_view()}] = text_of(library->value_at(i));
            }
        } else {
            return fail("\"library\" must be a string or an object");
        }
        if (manifest.libraries.empty()) {
            return fail("\"library\" has no entries");
        }
        if (const Value *shadow = root.find("shadow_copy")) {
            if (!shadow->is_bool()) {
                return fail("\"shadow_copy\" must be true or false");
            }
            manifest.shadow_copy = shadow->as_bool();
        }
        if (const Value *requires_ = root.find("requires")) {
            if (!requires_->is_array()) {
                return fail("\"requires\" must be an array of module names");
            }
            for (Foundation::usize i = 0; i < requires_->size(); ++i) {
                if (!requires_->at(i).is_string()) {
                    return fail("\"requires\" entries must be strings");
                }
                manifest.requires_modules.push_back(text_of(requires_->at(i)));
            }
        }
        return manifest;
    }

    std::expected<PluginManifest, PluginManifestError> read_plugin_manifest(const std::filesystem::path &file) {
        std::ifstream in{file, std::ios::binary};
        if (!in) {
            return fail("cannot open manifest " + file.string());
        }
        std::ostringstream text;
        text << in.rdbuf();
        auto manifest = parse_plugin_manifest(text.str(), file.parent_path().empty() ? std::filesystem::path{"."} : file.parent_path());
        if (!manifest) {
            manifest.error().message = file.string() + ": " + manifest.error().message;
        }
        return manifest;
    }

    std::expected<std::filesystem::path, PluginManifestError> resolve_plugin_library(const PluginManifest &manifest, std::string_view platform_key) {
        const std::string full = platform_key.empty() ? plugin_platform_key() : std::string{platform_key};
        const std::string os = full.substr(0, full.find('-'));
        for (const std::string &key : {full, os, std::string{"default"}}) {
            if (const auto found = manifest.libraries.find(key); found != manifest.libraries.end()) {
                const std::filesystem::path path{found->second};
                return path.is_absolute() ? path : (manifest.directory / path).lexically_normal();
            }
        }
        std::string keys;
        for (const auto &entry : manifest.libraries) {
            keys += (keys.empty() ? "" : ", ") + entry.first;
        }
        return fail("plugin \"" + manifest.name + "\" has no library for " + full + " (it has: " + keys + ")");
    }

    std::expected<void, PluginManifestError> check_plugin_abi(const PluginManifest &manifest, Foundation::u32 engine_major, Foundation::u32 engine_minor) {
        if (manifest.abi_major == 0 && manifest.abi_minor == 0) {
            return {};
        }
        if (manifest.abi_major != engine_major) {
            return fail("plugin \"" + manifest.name + "\" was built for C ABI " + std::to_string(manifest.abi_major) + "." + std::to_string(manifest.abi_minor) + " but this engine speaks " +
                        std::to_string(engine_major) + "." + std::to_string(engine_minor) + " (the major version must match)");
        }
        if (manifest.abi_minor > engine_minor) {
            return fail("plugin \"" + manifest.name + "\" needs C ABI " + std::to_string(manifest.abi_major) + "." + std::to_string(manifest.abi_minor) + " but this engine only has " +
                        std::to_string(engine_major) + "." + std::to_string(engine_minor));
        }
        return {};
    }

} // namespace SFT::Engine
