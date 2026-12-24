// The plugin manifest: parsing, platform selection, ABI checks and the error messages. Pure CPU.

#include <Engine/PluginManifest.hpp>

#include <cstdio>
#include <string>

using namespace SFT::Engine;

namespace {

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    bool error_mentions(const std::expected<PluginManifest, PluginManifestError> &r, const char *text) {
        return !r && r.error().message.cpp_string_view().find(text) != std::string::npos;
    }

} // namespace

int main() {
    const std::filesystem::path dir = "/games/demo";
    const auto full = parse_plugin_manifest(R"({
        "format": 1, "name": "ai", "language": "go", "version": "1.4.0", "description": "pathfinding", "abi": "0.57",
        "library": { "linux-x86_64": "ai/libai.so", "linux": "libai.so", "windows-x86_64": "ai\\ai.dll", "default": "generic.so" },
        "shadow_copy": true, "requires": ["scene", "physics"] })", dir);
    check(full.has_value(), "a full manifest parses");
    if (full) {
        check(full->name == "ai" && full->language == "go" && full->version == "1.4.0" && full->description == "pathfinding", "text fields");
        check(full->abi_major == 0 && full->abi_minor == 57, "the ABI requirement parses");
        check(full->shadow_copy && full->requires_modules.size() == 2 && full->requires_modules[1] == "physics", "flags and requirements");

        auto linux_x64 = resolve_plugin_library(*full, "linux-x86_64");
        check(linux_x64 && *linux_x64 == "/games/demo/ai/libai.so", "the exact platform key wins and resolves against the manifest folder");
        auto linux_arm = resolve_plugin_library(*full, "linux-aarch64");
        check(linux_arm && *linux_arm == "/games/demo/libai.so", "then the OS-only key");
        auto mac = resolve_plugin_library(*full, "macos-aarch64");
        check(mac && *mac == "/games/demo/generic.so", "then default");
        check(resolve_plugin_library(*full) && !plugin_platform_key().empty(), "the current platform resolves");
    }

    const auto shorthand = parse_plugin_manifest(R"({"name":"p","library":"libp.so"})", dir);
    check(shorthand && resolve_plugin_library(*shorthand, "windows-x86_64") && *resolve_plugin_library(*shorthand, "windows-x86_64") == "/games/demo/libp.so", "a plain string is the library for every platform");
    const auto absolute = parse_plugin_manifest(R"({"name":"p","library":"/opt/p/libp.so"})", dir);
    check(absolute && *resolve_plugin_library(*absolute, "linux-x86_64") == "/opt/p/libp.so", "an absolute library path is kept");
    const auto only_windows = parse_plugin_manifest(R"({"name":"p","library":{"windows-x86_64":"p.dll"}})", dir);
    const auto missing = only_windows ? resolve_plugin_library(*only_windows, "linux-x86_64") : std::unexpected(PluginManifestError{});
    check(!missing && missing.error().message.cpp_string_view().find("windows-x86_64") != std::string::npos && missing.error().message.cpp_string_view().find("linux-x86_64") != std::string::npos, "no library for the platform lists what the manifest has");

    check(error_mentions(parse_plugin_manifest("{\"name\":", dir), "JSON"), "invalid JSON is reported as such");
    check(error_mentions(parse_plugin_manifest("[]", dir), "object"), "a non-object manifest is refused");
    check(error_mentions(parse_plugin_manifest(R"({"library":"x"})", dir), "name"), "a name is required");
    check(error_mentions(parse_plugin_manifest(R"({"name":"p"})", dir), "library"), "a library is required");
    check(error_mentions(parse_plugin_manifest(R"({"name":"p","library":{}})", dir), "no entries"), "an empty library object is refused");
    check(error_mentions(parse_plugin_manifest(R"({"name":"p","library":"x","abi":"fifty"})", dir), "abi"), "a malformed ABI string is refused");
    check(error_mentions(parse_plugin_manifest(R"({"name":"p","library":"x","format":2})", dir), "format"), "an unknown format is refused");
    check(error_mentions(parse_plugin_manifest(R"({"name":"p","library":"x","requires":"scene"})", dir), "requires"), "requires must be an array");
    check(error_mentions(parse_plugin_manifest(R"({"name":"p","library":{"linux":3}})", dir), "linux"), "a non-string library entry names its key");
    check(error_mentions(read_plugin_manifest("/definitely/not/here.json"), "cannot open"), "a missing file is reported");

    PluginManifest abi;
    abi.name = "p";
    check(check_plugin_abi(abi, 0, 58).has_value(), "no ABI requirement accepts any engine");
    abi.abi_major = 0; abi.abi_minor = 57;
    check(check_plugin_abi(abi, 0, 57).has_value() && check_plugin_abi(abi, 0, 99).has_value(), "an engine with the same or a later minor accepts");
    check(!check_plugin_abi(abi, 0, 56).has_value() && check_plugin_abi(abi, 0, 56).error().message.cpp_string_view().find("0.57") != std::string::npos, "an older minor refuses, saying what is needed");
    check(!check_plugin_abi(abi, 1, 0).has_value(), "a different major refuses");

    if (failures == 0) std::printf("PluginManifestTest passed\n");
    return failures == 0 ? 0 : 1;
}
