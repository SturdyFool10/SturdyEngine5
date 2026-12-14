#pragma once

// Interaction profile paths and the extensions some of them need, for `InputBuilder::add_profile`. Only paths that were confirmed from a vendor's own
// documentation or the OpenXR registry are listed; button and axis paths of each profile are the vendor's to define (see its documentation).

#include <XR/Input.hpp>

namespace SFT::XR::profiles {

    /// Khronos' simple controller: select, menu, grip and aim pose, haptic. Every runtime has it.
    inline constexpr const char *khr_simple_controller = "/interaction_profiles/khr/simple_controller";

    /// Oculus (Meta) Touch controllers. SteamVR presents the Steam Frame's controllers to games as these by default.
    inline constexpr const char *oculus_touch_controller = "/interaction_profiles/oculus/touch_controller";

    /// The Steam Frame controller: needs `XR_VALVE_frame_controller_interaction`. Its input paths (Valve's Steamworks "Steam Frame Input" page): right hand
    /// `a b x y menu system bumper` (touch/click), `squeeze` and `trigger` (touch/click/value), `thumbstick` (touch/click/x/y/vector), `grip/pose`, `aim/pose`,
    /// output `haptic`; left hand `dpad_up dpad_down dpad_left dpad_right view system bumper` plus the same squeeze, trigger, thumbstick, poses and haptic.
    inline constexpr const char *valve_frame_controller = "/interaction_profiles/valve/frame_controller_valve";
    inline constexpr const char *valve_frame_controller_extension = "XR_VALVE_frame_controller_interaction";

    /// Khronos' generic controller (`XR_KHR_generic_controller`): thumbstick, trigger, squeeze, menu, A/B as a lowest common denominator across makers.
    inline constexpr const char *khr_generic_controller = "/interaction_profiles/khr/generic_controller";
    inline constexpr const char *khr_generic_controller_extension = "XR_KHR_generic_controller";

    /// HP Reverb G2 and Samsung Odyssey controllers (`XR_EXT_hp_mixed_reality_controller`, `XR_EXT_samsung_odyssey_controller`).
    inline constexpr const char *hp_mixed_reality_controller = "/interaction_profiles/hp/mixed_reality_controller";
    inline constexpr const char *hp_mixed_reality_controller_extension = "XR_EXT_hp_mixed_reality_controller";
    inline constexpr const char *samsung_odyssey_controller = "/interaction_profiles/samsung/odyssey_controller";
    inline constexpr const char *samsung_odyssey_controller_extension = "XR_EXT_samsung_odyssey_controller";

    /// Tracked hands as controllers (`XR_EXT_hand_interaction`): pinch, poke, aim and grasp poses and values. From the extension's specification (the paths are not
    /// in the C headers, so they are not checked here against the SDK); a wrong path is reported by the runtime at attach as a skipped profile.
    inline constexpr const char *ext_hand_interaction = "/interaction_profiles/ext/hand_interaction_ext";
    inline constexpr const char *ext_hand_interaction_extension = "XR_EXT_hand_interaction";
    /// The palm pose input path suffix (`XR_EXT_palm_pose`): `/user/hand/left/input/palm_ext/pose`.
    inline constexpr const char *palm_pose_left = "/user/hand/left/input/palm_ext/pose";
    inline constexpr const char *palm_pose_right = "/user/hand/right/input/palm_ext/pose";

    /// The eye gaze pseudo-device: one pose at `/user/eyes_ext/input/gaze_ext/pose` (needs `XR_EXT_eye_gaze_interaction`).
    inline constexpr const char *ext_eye_gaze = "/interaction_profiles/ext/eye_gaze_interaction";
    inline constexpr const char *ext_eye_gaze_pose = "/user/eyes_ext/input/gaze_ext/pose";

    /// An empty profile for the Steam Frame controller with its extension requirement set, ready for bindings.
    ///
    /// @return The profile; add `Binding`s to it.
    [[nodiscard]] inline InteractionProfile valve_frame_controller_profile() {
        InteractionProfile profile;
        profile.path = valve_frame_controller;
        profile.required_extension = valve_frame_controller_extension;
        return profile;
    }

} // namespace SFT::XR::profiles
