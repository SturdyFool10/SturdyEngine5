#pragma once

// Runtime-driven foveation (`XR_FB_foveation` family, with `XR_META_foveation_eye_tracked`): the application asks the runtime for a foveation profile, creates
// its swapchains with density-map support, and renders into the fragment density maps the runtime supplies; with eye tracking on, the runtime moves the fine
// region with the user's gaze itself. This is the path Valve lists as recommended for the Steam Frame (its Steamworks "Custom Engines" page names
// `XR_FB_foveation`, `XR_FB_foveation_configuration`, `XR_FB_foveation_vulkan`, `XR_FB_swapchain_update_state`, `XR_META_foveation_eye_tracked` and
// `XR_META_vulkan_swapchain_create_info`), and it is Meta's own on Quest.
//
// The other path, owned by the application, is `Gaze::plan_view_rate_maps`: the engine computes the rate map from the gaze itself (VRS on Vulkan/D3D12). Prefer
// this runtime path where the runtime offers it (the compositor can then also use the density map), and the engine's own where it does not or where the
// application needs control of the shape.
//
// The fragment density map images themselves come from `xrGetSwapchainImageFoveationVulkanFB` (Vulkan side, Core/Vulkan/Xr); this file covers what is
// graphics-API independent: the profile, applying it to a swapchain, and the eye-tracked foveation centres.

#include <XR/Session.hpp>

#include <vector>

namespace SFT::XR {

    /// What the runtime offers for foveation.
    struct RuntimeFoveationSupport {
        bool foveation = false;               // XR_FB_foveation
        bool configuration = false;           // XR_FB_foveation_configuration
        bool swapchain_update_state = false;  // XR_FB_swapchain_update_state
        bool vulkan = false;                  // XR_FB_foveation_vulkan
        bool eye_tracked_extension = false;   // XR_META_foveation_eye_tracked enabled
        bool eye_tracked = false;             // ... and the headset says it can do it (XrSystemFoveationEyeTrackedPropertiesMETA)

        /// Everything a profile needs is there.
        [[nodiscard]] bool profiles_usable() const noexcept { return foveation && configuration && swapchain_update_state; }
    };

    /// From the extensions enabled on the instance and the headset's capability.
    ///
    /// @param instance The instance (extensions are what it enabled).
    /// @param system The headset (`SystemInfo::foveation_eye_tracked`).
    [[nodiscard]] RuntimeFoveationSupport runtime_foveation_support(const Instance &instance, const SystemInfo &system) noexcept;

    /// How aggressively the runtime foveates (`XrFoveationLevelFB`).
    enum class FoveationLevel : u32 { None, Low, Medium, High };

    struct FoveationProfileDesc {
        FoveationLevel level = FoveationLevel::High;
        /// Shifts the fine region vertically, in the runtime's units (fixed foveation only).
        f32 vertical_offset = 0.0f;
        /// Let the runtime raise and lower the level with GPU load.
        bool dynamic = false;
        /// Move the fine region with the gaze (needs `eye_tracked` support; silently fixed otherwise unless `require_eye_tracking`).
        bool eye_tracked = false;
        /// Fail instead of falling back to fixed foveation when eye tracking is not available.
        bool require_eye_tracking = false;
    };

    /// Which profile of a `RuntimeFoveation` (an index; `none` clears foveation).
    struct FoveationProfileId {
        u32 index = ~0u;
        [[nodiscard]] bool valid() const noexcept { return index != ~0u; }
    };

    /// The runtime's current foveation centres, one per eye.
    struct EyeTrackedFoveation {
        /// The runtime found the eyes and the centres follow them; otherwise they are whatever fixed foveation uses.
        bool valid = false;
        /// Per eye (0 left, 1 right), as the extension defines them (`XrFoveationEyeTrackedStateMETA::foveationCenter`).
        glm::vec2 centers[2] = {glm::vec2(0.0f), glm::vec2(0.0f)};
    };

    /// Profiles and their application to swapchains. Move-only; destroy before the session.
    class RuntimeFoveation {
      public:
        RuntimeFoveation() noexcept = default;
        ~RuntimeFoveation();
        RuntimeFoveation(const RuntimeFoveation &) = delete;
        RuntimeFoveation &operator=(const RuntimeFoveation &) = delete;
        RuntimeFoveation(RuntimeFoveation &&other) noexcept;
        RuntimeFoveation &operator=(RuntimeFoveation &&other) noexcept;

        /// Resolves the extension's functions.
        ///
        /// @param instance The instance; `XR_FB_foveation`, `XR_FB_foveation_configuration` and `XR_FB_swapchain_update_state` must be enabled.
        /// @param session The session (must outlive this object).
        /// @param system The headset.
        ///
        /// @return The object, or `Unsupported` naming what is missing.
        [[nodiscard]] static Expected<RuntimeFoveation> create(const Instance &instance, const Session &session, const SystemInfo &system);

        [[nodiscard]] const RuntimeFoveationSupport &support() const noexcept { return support_; }

        /// Creates a profile.
        ///
        /// @param desc Level, vertical offset, dynamic, eye tracking.
        ///
        /// @return Its id, `Unsupported` when eye tracking is required but absent, or the runtime's error.
        [[nodiscard]] Expected<FoveationProfileId> create_profile(const FoveationProfileDesc &desc);

        /// Applies a profile to a swapchain created with `SwapchainDesc::foveation_density_map`.
        ///
        /// @param swapchain The swapchain.
        /// @param profile A profile of this object, or an invalid id to clear foveation.
        ///
        /// @return Success or the runtime's error.
        [[nodiscard]] Expected<void> apply(const Swapchain &swapchain, FoveationProfileId profile) const;

        /// The eye-tracked foveation centres for the frame. Call between `begin_frame` and `end_frame`.
        ///
        /// @return The state, `Unsupported` without `XR_META_foveation_eye_tracked`, or the runtime's error.
        [[nodiscard]] Expected<EyeTrackedFoveation> eye_tracked_state() const;

      private:
        void destroy() noexcept;

        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSession session_ = XR_NULL_HANDLE;
        RuntimeFoveationSupport support_;
        PFN_xrCreateFoveationProfileFB create_profile_ = nullptr;
        PFN_xrDestroyFoveationProfileFB destroy_profile_ = nullptr;
        PFN_xrUpdateSwapchainFB update_swapchain_ = nullptr;
        PFN_xrGetFoveationEyeTrackedStateMETA get_eye_tracked_ = nullptr;
        std::vector<XrFoveationProfileFB> profiles_;
    };

} // namespace SFT::XR
