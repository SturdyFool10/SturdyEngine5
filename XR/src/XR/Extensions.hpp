#pragma once

// The OpenXR extensions the engine knows, what each is for, and when it is switched on.
//
// Policy is the point. An extension that only adds capability the engine can use when it is there (a composition layer type, a time conversion, a hand tracker)
// is enabled by default whenever the runtime offers it, like dynamic rendering in Vulkan: the application never has to know the name, and `Instance::features()`
// says what ended up available. An extension that changes behaviour or costs something is opt-in. An extension tied to the graphics API is chosen by the backend.
// Passive vendor extensions (the runtime-foveation family) are on by default too: they do nothing until a profile is created, and having them on means the
// foveation mode can change while the app runs without rebuilding the OpenXR instance.
//
// Nothing here requires an extension: every default is "when offered". Code that needs a capability checks `Features`, never the extension's name.

#include <Foundation/Types.hpp>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace SFT::XR {

    /// When an extension is enabled.
    enum class ExtensionPolicy : u32 {
        /// Whenever the runtime offers it (unless the application disables it).
        DefaultOn,
        /// Only when the application asks by name (`InstanceDesc::opt_in_extensions`); it changes behaviour or costs time or memory.
        OptIn,
        /// Only for a requested `Feature` (runtime foveation, ...) or by the graphics backend; never on its own.
        WhenNeeded,
    };

    enum class ExtensionCategory : u32 {
        Graphics,
        Time,
        Layers,
        Rendering,
        Input,
        Tracking,
        Presence,
        Performance,
        Haptics,
        Models,
        Async,
        Debug,
        Foveation,
        Vendor,
    };

    /// Something an application can ask for that needs extensions on that are not on by default.
    enum class Feature : u32 {
        /// `XR_FB_foveation` family + `XR_META_foveation_eye_tracked`: the runtime drives foveation (the Steam Frame's recommended path, and Quest's). On by default
        /// already; the feature exists so a title can state the dependency (and still get it if defaults are turned off).
        RuntimeFoveation,
        /// `XR_EXT_debug_utils`: the runtime's own validation messages and object names in the engine log.
        DebugUtils,
        /// `XR_EXT_frame_synthesis`: motion vectors and depth let the compositor synthesize frames (changes the frame interval contract).
        FrameSynthesis,
    };

    struct ExtensionInfo {
        std::string_view name;
        ExtensionCategory category = ExtensionCategory::Vendor;
        ExtensionPolicy policy = ExtensionPolicy::WhenNeeded;
        /// What it gives the engine, in a line.
        std::string_view purpose;
    };

    /// Every extension the engine has a policy for.
    ///
    /// @return The table, in the order defaults are enabled in.
    [[nodiscard]] std::span<const ExtensionInfo> known_extensions() noexcept;

    /// @param name Extension name.
    /// @return Its entry, or null for an extension the engine has no policy for.
    [[nodiscard]] const ExtensionInfo *find_extension(std::string_view name) noexcept;

    /// The extensions enabled by default (when offered).
    [[nodiscard]] std::vector<std::string> default_extensions();

    /// The extensions a feature needs.
    ///
    /// @param feature The feature.
    [[nodiscard]] std::vector<std::string> extensions_for(Feature feature);

    /// What the runtime made available, as capabilities. Filled from the enabled extension list; a `true` means the extension is enabled, which for
    /// hardware-dependent ones (hand tracking, eye gaze, parametric haptics) is *not* the same as the headset supporting it: see `SystemInfo`.
    struct Features {
        // Time.
        bool convert_timespec_time = false;
        bool convert_win32_performance_counter = false;
        // Layers.
        bool layer_depth = false;
        bool layer_color_scale_bias = false;
        bool layer_cube = false;
        bool layer_cylinder = false;
        bool layer_equirect = false;
        bool layer_equirect2 = false;
        bool layer_inverted_alpha = false;
        bool frame_synthesis = false;
        // Rendering and spaces.
        bool visibility_mask = false;
        bool locate_spaces = false;
        bool local_floor = false;
        // Input.
        bool generic_controller = false;
        bool binding_modification = false;
        bool dpad_binding = false;
        bool hp_mixed_reality_controller = false;
        bool samsung_odyssey_controller = false;
        bool valve_frame_controller = false;
        bool hand_interaction = false;
        bool palm_pose = false;
        bool haptic_parametric = false;
        bool battery_state_display = false;
        // Tracking and presence.
        bool eye_gaze_interaction = false;
        bool hand_tracking = false;
        bool hand_tracking_data_source = false;
        bool hand_joints_motion_range = false;
        bool user_presence = false;
        // Performance.
        bool performance_settings = false;
        bool thermal_query = false;
        // Models, async, debug.
        bool render_model = false;
        bool interaction_render_model = false;
        bool future = false;
        bool debug_utils = false;
        bool maintenance1 = false;
        // Runtime foveation.
        bool foveation = false;
        bool foveation_eye_tracked = false;
    };

    /// @param enabled The enabled extension names.
    /// @return What they make available.
    [[nodiscard]] Features features_from_extensions(std::span<const std::string> enabled) noexcept;

} // namespace SFT::XR
