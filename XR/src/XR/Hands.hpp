#pragma once

// `XR_EXT_hand_tracking` with its two companions: 26 joint poses per hand, where the data comes from (`XR_EXT_hand_tracking_data_source`: cameras or a held
// controller's own finger sensing) and how the joints behave while a controller is held (`XR_EXT_hand_joints_motion_range`: unobstructed, or conforming to the
// controller). Hand tracking is hardware-dependent: `SystemInfo::hand_tracking` says whether this headset has it, and a tracker is only created when it does.

#include <XR/Session.hpp>

#include <array>

namespace SFT::XR {

    enum class Hand : u32 { Left, Right };

    inline constexpr u32 hand_joint_count = 26;

    /// The joints in OpenXR's order (`XrHandJointEXT`): palm, wrist, then metacarpal/proximal/(intermediate)/distal/tip for each finger.
    enum class HandJoint : u32 {
        Palm = 0,
        Wrist,
        ThumbMetacarpal,
        ThumbProximal,
        ThumbDistal,
        ThumbTip,
        IndexMetacarpal,
        IndexProximal,
        IndexIntermediate,
        IndexDistal,
        IndexTip,
        MiddleMetacarpal,
        MiddleProximal,
        MiddleIntermediate,
        MiddleDistal,
        MiddleTip,
        RingMetacarpal,
        RingProximal,
        RingIntermediate,
        RingDistal,
        RingTip,
        LittleMetacarpal,
        LittleProximal,
        LittleIntermediate,
        LittleDistal,
        LittleTip,
    };

    /// Where the hand data comes from.
    enum class HandDataSource : u32 {
        /// Not reported (the extension is absent or the runtime did not say).
        Unknown,
        /// Cameras see the hand: the real hand, fingers free.
        Unobstructed,
        /// The pose of a held controller's sensing: the hand conforms to the controller.
        Controller,
    };

    /// How the joints are allowed to move while a controller is held.
    enum class HandMotionRange : u32 {
        /// The hand as it really is, fingers possibly through the controller.
        Unobstructed,
        /// Fingers wrapped around the controller, never through it.
        ConformingToController,
    };

    struct HandJointPose {
        Pose pose;
        /// The joint's radius (half its thickness), metres: for collision capsules and rendering.
        f32 radius = 0.0f;
        bool position_valid = false;
        bool orientation_valid = false;
        bool position_tracked = false;
        bool orientation_tracked = false;
        /// Velocities, only meaningful where `velocity_valid`.
        glm::vec3 linear_velocity{0.0f};
        glm::vec3 angular_velocity{0.0f};
        bool velocity_valid = false;
    };

    struct HandState {
        /// The hand is tracked this frame. When false every joint is invalid.
        bool active = false;
        HandDataSource source = HandDataSource::Unknown;
        std::array<HandJointPose, hand_joint_count> joints{};

        /// The pose of one joint; check its validity flags before using position or orientation.
        [[nodiscard]] const HandJointPose &joint(HandJoint j) const noexcept { return joints[static_cast<usize>(j)]; }

        /// Distance between the thumb and index fingertips in metres, or a negative value when either is untracked: the pinch gesture's input.
        [[nodiscard]] f32 pinch_distance() const noexcept;
    };

    struct HandTrackerDesc {
        Hand hand = Hand::Left;
        HandMotionRange motion_range = HandMotionRange::Unobstructed;
        /// Preferred sources in order (`XR_EXT_hand_tracking_data_source`); empty lets the runtime choose.
        std::vector<HandDataSource> sources;
        /// Ask for joint velocities too (a runtime that cannot give them leaves `velocity_valid` false).
        bool velocities = true;
    };

    /// One hand's tracker. Move-only; destroy before the session.
    class HandTracker {
      public:
        HandTracker() noexcept = default;
        ~HandTracker();
        HandTracker(const HandTracker &) = delete;
        HandTracker &operator=(const HandTracker &) = delete;
        HandTracker(HandTracker &&other) noexcept;
        HandTracker &operator=(HandTracker &&other) noexcept;

        /// Creates a tracker.
        ///
        /// @param instance Instance with `XR_EXT_hand_tracking` enabled.
        /// @param session The session (must outlive the tracker).
        /// @param system The headset: `SystemInfo::hand_tracking` must be true.
        /// @param desc Which hand and how.
        ///
        /// @return The tracker, or `Unsupported` saying whether the extension or the hardware is missing.
        [[nodiscard]] static Expected<HandTracker> create(const Instance &instance, const Session &session, const SystemInfo &system, const HandTrackerDesc &desc);

        /// Locates the joints.
        ///
        /// @param base The space the joint poses are expressed in.
        /// @param time `FrameState::predicted_display_time`.
        ///
        /// @return The hand (inactive when untracked: not an error), or the runtime's error.
        [[nodiscard]] Expected<HandState> locate(const Space &base, i64 time) const;

        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }
        [[nodiscard]] const HandTrackerDesc &desc() const noexcept { return desc_; }

      private:
        void destroy() noexcept;

        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrHandTrackerEXT handle_ = XR_NULL_HANDLE;
        PFN_xrDestroyHandTrackerEXT destroy_ = nullptr;
        PFN_xrLocateHandJointsEXT locate_ = nullptr;
        HandTrackerDesc desc_;
        bool data_source_ = false;
        bool motion_range_ = false;
    };

} // namespace SFT::XR
