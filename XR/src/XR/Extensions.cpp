#include <XR/Extensions.hpp>

#include <algorithm>
#include <array>

namespace SFT::XR {

    namespace {

        using C = ExtensionCategory;
        using P = ExtensionPolicy;

        // The order is the order defaults are enabled in; eye gaze first because gaze is the capability the engine most wants to find.
        constexpr auto table = std::to_array<ExtensionInfo>({
            {"XR_EXT_eye_gaze_interaction", C::Tracking, P::DefaultOn, "gaze pose from the headset's eye tracker"},
            {"XR_EXT_user_presence", C::Presence, P::DefaultOn, "headset worn / removed"},
            {"XR_EXT_hand_tracking", C::Tracking, P::DefaultOn, "26 joint poses per hand"},
            {"XR_EXT_hand_tracking_data_source", C::Tracking, P::DefaultOn, "whether hand data is camera-tracked or controller-conformed"},
            {"XR_EXT_hand_joints_motion_range", C::Tracking, P::DefaultOn, "hand joints conforming to a held controller or unobstructed"},
            {"XR_EXT_hand_interaction", C::Input, P::DefaultOn, "pinch, poke, aim and grasp poses and select/grasp values from tracked hands"},
            {"XR_EXT_palm_pose", C::Input, P::DefaultOn, "palm pose input path on controllers and hands"},
            {"XR_KHR_composition_layer_depth", C::Layers, P::DefaultOn, "submit depth with projection layers for better reprojection"},
            {"XR_KHR_visibility_mask", C::Rendering, P::DefaultOn, "the part of each eye's image the lens never shows"},
            {"XR_KHR_composition_layer_color_scale_bias", C::Layers, P::DefaultOn, "fade or tint a layer in the compositor"},
            {"XR_KHR_composition_layer_cube", C::Layers, P::DefaultOn, "cube-map layer (skyboxes composited by the runtime)"},
            {"XR_KHR_composition_layer_cylinder", C::Layers, P::DefaultOn, "curved panel layer"},
            {"XR_KHR_composition_layer_equirect", C::Layers, P::DefaultOn, "equirectangular 360 layer"},
            {"XR_KHR_composition_layer_equirect2", C::Layers, P::DefaultOn, "equirectangular layer with explicit angles"},
            {"XR_EXT_composition_layer_inverted_alpha", C::Layers, P::DefaultOn, "alpha where 1 means transparent"},
            {"XR_KHR_convert_timespec_time", C::Time, P::DefaultOn, "convert between the OS monotonic clock and OpenXR time"},
            {"XR_KHR_win32_convert_performance_counter_time", C::Time, P::DefaultOn, "convert between QueryPerformanceCounter and OpenXR time"},
            {"XR_KHR_locate_spaces", C::Tracking, P::DefaultOn, "locate many spaces in one call"},
            {"XR_EXT_local_floor", C::Rendering, P::DefaultOn, "a local reference space with its origin on the floor"},
            {"XR_KHR_maintenance1", C::Rendering, P::DefaultOn, "specification corrections the runtime then follows"},
            {"XR_KHR_generic_controller", C::Input, P::DefaultOn, "a controller profile for any controller with common inputs"},
            {"XR_KHR_binding_modification", C::Input, P::DefaultOn, "attach modifications (dpad, thresholds) to suggested bindings"},
            {"XR_EXT_dpad_binding", C::Input, P::DefaultOn, "make a thumbstick or trackpad act as a dpad"},
            {"XR_EXT_hp_mixed_reality_controller", C::Input, P::DefaultOn, "HP Reverb G2 controllers"},
            {"XR_EXT_samsung_odyssey_controller", C::Input, P::DefaultOn, "Samsung Odyssey controllers"},
            {"XR_VALVE_frame_controller_interaction", C::Input, P::DefaultOn, "Steam Frame controllers' own buttons and offsets"},
            {"XR_EXT_haptic_parametric", C::Haptics, P::DefaultOn, "parametric (amplitude/frequency curves, transients) vibration"},
            {"XR_EXT_interaction_profile_battery_state_display", C::Input, P::DefaultOn, "the runtime shows controller battery state"},
            {"XR_EXT_performance_settings", C::Performance, P::DefaultOn, "ask for CPU/GPU performance levels, hear about thermal limits"},
            {"XR_EXT_thermal_query", C::Performance, P::DefaultOn, "query the temperature trend"},
            {"XR_EXT_render_model", C::Models, P::DefaultOn, "the runtime's glTF models of devices"},
            {"XR_EXT_interaction_render_model", C::Models, P::DefaultOn, "the 3D model of the controller in the user's hand"},
            {"XR_EXT_future", C::Async, P::DefaultOn, "non-blocking requests"},
            {"XR_FB_foveation", C::Foveation, P::DefaultOn, "runtime foveation profiles"},
            {"XR_FB_foveation_configuration", C::Foveation, P::DefaultOn, "foveation level and dynamic mode"},
            {"XR_FB_swapchain_update_state", C::Foveation, P::DefaultOn, "apply a foveation profile to a swapchain"},
            {"XR_FB_foveation_vulkan", C::Foveation, P::DefaultOn, "the runtime's fragment density map images (Vulkan)"},
            {"XR_META_foveation_eye_tracked", C::Foveation, P::DefaultOn, "the runtime moves the fine region with the gaze"},
            {"XR_META_vulkan_swapchain_create_info", C::Foveation, P::DefaultOn, "extra Vulkan usage flags for foveated swapchains"},
            {"XR_EXT_debug_utils", C::Debug, P::OptIn, "the runtime's validation messages and object names"},
            {"XR_EXT_frame_synthesis", C::Layers, P::OptIn, "motion vectors and depth for compositor frame synthesis"},
            {"XR_KHR_vulkan_enable2", C::Graphics, P::WhenNeeded, "Vulkan session binding with the runtime creating instance and device"},
            {"XR_KHR_D3D12_enable", C::Graphics, P::WhenNeeded, "Direct3D 12 session binding"},
            {"XR_KHR_metal_enable", C::Graphics, P::WhenNeeded, "Metal session binding"},
            {"XR_FB_eye_tracking_social", C::Vendor, P::WhenNeeded, "Meta per-eye gaze for avatars (permission gated)"},
            {"XR_ANDROID_eye_tracking", C::Vendor, P::WhenNeeded, "Android XR eye tracking (permission gated)"},
            {"XR_VARJO_quad_views", C::Vendor, P::WhenNeeded, "two wide and two foveated views"},
            {"XR_VARJO_foveated_rendering", C::Vendor, P::WhenNeeded, "Varjo's gaze-driven foveated views"},
            {"XR_MND_headless", C::Vendor, P::WhenNeeded, "a session with no graphics (Monado)"},
            {"XR_KHR_vulkan_enable", C::Graphics, P::WhenNeeded, "legacy Vulkan binding (not used)"},
            {"XR_KHR_opengl_enable", C::Graphics, P::WhenNeeded, "OpenGL binding (not used)"},
            {"XR_KHR_D3D11_enable", C::Graphics, P::WhenNeeded, "Direct3D 11 binding (not used)"},
            {"XR_EXT_conformance_automation", C::Debug, P::WhenNeeded, "conformance testing"},
            {"XR_EXT_spatial_entity", C::Tracking, P::WhenNeeded, "spatial entities (anchors, planes, meshes): not yet used"},
            {"XR_EXT_plane_detection", C::Tracking, P::WhenNeeded, "plane detection: not yet used"},
            {"XR_EXT_spatial_marker_tracking", C::Tracking, P::WhenNeeded, "QR/Aruco marker tracking: not yet used"},
            {"XR_EXT_spatial_anchor", C::Tracking, P::WhenNeeded, "spatial anchors: not yet used"},
            {"XR_EXT_spatial_persistence", C::Tracking, P::WhenNeeded, "persistent anchors: not yet used"},
            {"XR_EXT_spatial_mesh_tracking", C::Tracking, P::WhenNeeded, "scene mesh: not yet used"},
            {"XR_FB_passthrough", C::Vendor, P::WhenNeeded, "Meta passthrough: not yet used"},
            {"XR_HTC_passthrough", C::Vendor, P::WhenNeeded, "HTC passthrough: not yet used"},
        });

        [[nodiscard]] bool has(std::span<const std::string> enabled, std::string_view name) noexcept {
            return std::ranges::any_of(enabled, [&](const std::string &e) { return e == name; });
        }

    } // namespace

    std::span<const ExtensionInfo> known_extensions() noexcept { return table; }

    const ExtensionInfo *find_extension(std::string_view name) noexcept {
        const auto it = std::ranges::find_if(table, [&](const ExtensionInfo &e) { return e.name == name; });
        return it == table.end() ? nullptr : &*it;
    }

    std::vector<std::string> default_extensions() {
        std::vector<std::string> names;
        for (const ExtensionInfo &e : table) {
            if (e.policy == ExtensionPolicy::DefaultOn) {
                names.emplace_back(e.name);
            }
        }
        return names;
    }

    std::vector<std::string> extensions_for(Feature feature) {
        switch (feature) {
            case Feature::RuntimeFoveation:
                return {"XR_FB_foveation", "XR_FB_foveation_configuration", "XR_FB_swapchain_update_state", "XR_FB_foveation_vulkan", "XR_META_foveation_eye_tracked",
                        "XR_META_vulkan_swapchain_create_info"};
            case Feature::DebugUtils:
                return {"XR_EXT_debug_utils"};
            case Feature::FrameSynthesis:
                return {"XR_EXT_frame_synthesis"};
        }
        return {};
    }

    Features features_from_extensions(std::span<const std::string> e) noexcept {
        Features f;
        f.convert_timespec_time = has(e, "XR_KHR_convert_timespec_time");
        f.convert_win32_performance_counter = has(e, "XR_KHR_win32_convert_performance_counter_time");
        f.layer_depth = has(e, "XR_KHR_composition_layer_depth");
        f.layer_color_scale_bias = has(e, "XR_KHR_composition_layer_color_scale_bias");
        f.layer_cube = has(e, "XR_KHR_composition_layer_cube");
        f.layer_cylinder = has(e, "XR_KHR_composition_layer_cylinder");
        f.layer_equirect = has(e, "XR_KHR_composition_layer_equirect");
        f.layer_equirect2 = has(e, "XR_KHR_composition_layer_equirect2");
        f.layer_inverted_alpha = has(e, "XR_EXT_composition_layer_inverted_alpha");
        f.frame_synthesis = has(e, "XR_EXT_frame_synthesis");
        f.visibility_mask = has(e, "XR_KHR_visibility_mask");
        f.locate_spaces = has(e, "XR_KHR_locate_spaces");
        f.local_floor = has(e, "XR_EXT_local_floor");
        f.generic_controller = has(e, "XR_KHR_generic_controller");
        f.binding_modification = has(e, "XR_KHR_binding_modification");
        f.dpad_binding = has(e, "XR_EXT_dpad_binding");
        f.hp_mixed_reality_controller = has(e, "XR_EXT_hp_mixed_reality_controller");
        f.samsung_odyssey_controller = has(e, "XR_EXT_samsung_odyssey_controller");
        f.valve_frame_controller = has(e, "XR_VALVE_frame_controller_interaction");
        f.hand_interaction = has(e, "XR_EXT_hand_interaction");
        f.palm_pose = has(e, "XR_EXT_palm_pose");
        f.haptic_parametric = has(e, "XR_EXT_haptic_parametric");
        f.battery_state_display = has(e, "XR_EXT_interaction_profile_battery_state_display");
        f.eye_gaze_interaction = has(e, "XR_EXT_eye_gaze_interaction");
        f.hand_tracking = has(e, "XR_EXT_hand_tracking");
        f.hand_tracking_data_source = has(e, "XR_EXT_hand_tracking_data_source");
        f.hand_joints_motion_range = has(e, "XR_EXT_hand_joints_motion_range");
        f.user_presence = has(e, "XR_EXT_user_presence");
        f.performance_settings = has(e, "XR_EXT_performance_settings");
        f.thermal_query = has(e, "XR_EXT_thermal_query");
        f.render_model = has(e, "XR_EXT_render_model");
        f.interaction_render_model = has(e, "XR_EXT_interaction_render_model");
        f.future = has(e, "XR_EXT_future");
        f.debug_utils = has(e, "XR_EXT_debug_utils");
        f.maintenance1 = has(e, "XR_KHR_maintenance1");
        f.foveation = has(e, "XR_FB_foveation");
        f.foveation_eye_tracked = has(e, "XR_META_foveation_eye_tracked");
        return f;
    }

} // namespace SFT::XR
