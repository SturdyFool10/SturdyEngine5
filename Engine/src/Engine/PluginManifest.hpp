#pragma once

// A plugin manifest: one small JSON file that says how to load a plugin, so shipping a plugin is "put these files in a folder" the same way for every
// language (the role Godot's `.gdextension` file plays for GDExtension). The engine's plugin loader (`sturdy_plugin_load`) takes a library path; the manifest
// adds the parts a path cannot say: which library file for which platform, the ABI the plugin was built against, whether to shadow-copy it for hot reload,
// and what it needs.
//
//     {
//       "format": 1,
//       "name": "ai",
//       "language": "go",
//       "version": "1.4.0",
//       "description": "Pathfinding and target selection",
//       "abi": "0.57",
//       "library": { "linux-x86_64": "ai/libai.so", "windows-x86_64": "ai/ai.dll", "macos-aarch64": "ai/libai.dylib", "default": "libai.so" },
//       "shadow_copy": true,
//       "requires": ["scene"]
//     }
//
// Library paths are relative to the manifest's folder. The library is picked by the first key that exists of `<os>-<arch>`, `<os>`, `default`
// (os: linux, windows, macos, freebsd; arch: x86_64, aarch64). `abi` is the lowest `major.minor` of the C ABI the plugin needs: a different major, or an
// engine older than that minor, refuses it with a message instead of a crash inside the plugin. `requires` names modules (or other plugins' modules) that must
// start before this plugin's; the loader reports them so the game can order its `after` lists.

#include <Foundation/Types.hpp>
#include <Foundation/UString.hpp>

#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace SFT::Engine {

    /// Why a manifest could not be read or used.
    struct PluginManifestError {
        UString message;
    };

    /// What a manifest file says.
    struct PluginManifest {
        UString name;
        UString language;
        UString version;
        UString description;
        /// Lowest C ABI `major.minor` the plugin needs; major 0 / minor 0 when the manifest does not say.
        Foundation::u32 abi_major = 0;
        Foundation::u32 abi_minor = 0;
        /// Platform key (`linux-x86_64`, `linux`, `default`, ...) to a library path relative to `directory`.
        std::map<UString, std::filesystem::path> libraries;
        bool shadow_copy = false;
        std::vector<UString> requires_modules;
        /// The folder the manifest is in; relative library paths resolve against it.
        std::filesystem::path directory;
    };

    /// `<os>-<arch>` of this build: "linux-x86_64", "windows-aarch64", "macos-aarch64", ...
    [[nodiscard]] std::string plugin_platform_key();

    /// Parses manifest text. `directory` is where relative paths resolve from.
    [[nodiscard]] std::expected<PluginManifest, PluginManifestError> parse_plugin_manifest(std::string_view text, const std::filesystem::path &directory);

    /// Reads and parses a manifest file.
    [[nodiscard]] std::expected<PluginManifest, PluginManifestError> read_plugin_manifest(const std::filesystem::path &file);

    /// The library to open on this platform: the first of `<os>-<arch>`, `<os>`, `default` the manifest has, made absolute against its folder. An error that
    /// lists the keys the manifest does have when none matches.
    [[nodiscard]] std::expected<std::filesystem::path, PluginManifestError> resolve_plugin_library(const PluginManifest &manifest, std::string_view platform_key = {});

    /// Whether an engine speaking C ABI `major.minor` can load the plugin; the error says what is wrong.
    [[nodiscard]] std::expected<void, PluginManifestError> check_plugin_abi(const PluginManifest &manifest, Foundation::u32 engine_major, Foundation::u32 engine_minor);

} // namespace SFT::Engine
