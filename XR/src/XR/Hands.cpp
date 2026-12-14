#include <XR/Hands.hpp>

#include <cmath>

namespace SFT::XR {

    namespace {

        [[nodiscard]] Pose pose_from(const XrPosef &pose) noexcept {
            return Pose{glm::vec3(pose.position.x, pose.position.y, pose.position.z),
                        glm::quat(pose.orientation.w, pose.orientation.x, pose.orientation.y, pose.orientation.z)};
        }

        [[nodiscard]] XrHandTrackingDataSourceEXT to_xr(HandDataSource source) noexcept {
            return source == HandDataSource::Controller ? XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT : XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
        }

    } // namespace

    f32 HandState::pinch_distance() const noexcept {
        const HandJointPose &thumb = joint(HandJoint::ThumbTip);
        const HandJointPose &index = joint(HandJoint::IndexTip);
        if (!active || !thumb.position_valid || !index.position_valid) {
            return -1.0f;
        }
        return glm::distance(thumb.pose.position, index.pose.position);
    }

    HandTracker::~HandTracker() { destroy(); }

    HandTracker::HandTracker(HandTracker &&other) noexcept
        : api_(other.api_), instance_(other.instance_), handle_(other.handle_), destroy_(other.destroy_), locate_(other.locate_), desc_(std::move(other.desc_)),
          data_source_(other.data_source_), motion_range_(other.motion_range_) {
        other.handle_ = XR_NULL_HANDLE;
    }

    HandTracker &HandTracker::operator=(HandTracker &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = other.api_;
            instance_ = other.instance_;
            handle_ = other.handle_;
            destroy_ = other.destroy_;
            locate_ = other.locate_;
            desc_ = std::move(other.desc_);
            data_source_ = other.data_source_;
            motion_range_ = other.motion_range_;
            other.handle_ = XR_NULL_HANDLE;
        }
        return *this;
    }

    void HandTracker::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && destroy_ != nullptr) {
            (void)destroy_(handle_);
        }
        handle_ = XR_NULL_HANDLE;
    }

    Expected<HandTracker> HandTracker::create(const Instance &instance, const Session &session, const SystemInfo &system, const HandTrackerDesc &desc) {
        if (!instance.features().hand_tracking) {
            return fail(ErrorKind::Unsupported, "XR_EXT_hand_tracking is not enabled (the runtime does not offer it, or it was disabled)");
        }
        if (!system.hand_tracking) {
            return fail(ErrorKind::Unsupported, "this headset reports no hand tracking (XrSystemHandTrackingPropertiesEXT::supportsHandTracking is false)");
        }
        const auto create = instance.function<PFN_xrCreateHandTrackerEXT>("xrCreateHandTrackerEXT");
        HandTracker tracker;
        tracker.destroy_ = instance.function<PFN_xrDestroyHandTrackerEXT>("xrDestroyHandTrackerEXT");
        tracker.locate_ = instance.function<PFN_xrLocateHandJointsEXT>("xrLocateHandJointsEXT");
        if (create == nullptr || tracker.destroy_ == nullptr || tracker.locate_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime enables XR_EXT_hand_tracking but does not provide xrCreateHandTrackerEXT / xrDestroyHandTrackerEXT / xrLocateHandJointsEXT");
        }

        // The requested data sources ride on the create info, when that extension is on.
        std::vector<XrHandTrackingDataSourceEXT> sources;
        for (const HandDataSource source : desc.sources) {
            if (source != HandDataSource::Unknown) {
                sources.push_back(to_xr(source));
            }
        }
        XrHandTrackingDataSourceInfoEXT source_info{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT};
        source_info.requestedDataSourceCount = static_cast<u32>(sources.size());
        source_info.requestedDataSources = sources.empty() ? nullptr : sources.data();
        tracker.data_source_ = instance.features().hand_tracking_data_source;

        XrHandTrackerCreateInfoEXT info{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        info.hand = desc.hand == Hand::Left ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
        info.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        if (tracker.data_source_ && !sources.empty()) {
            info.next = &source_info;
        }
        if (const XrResult result = create(session.handle(), &info, &tracker.handle_); XR_FAILED(result)) {
            tracker.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(session.api(), session.instance_handle(), result, "xrCreateHandTrackerEXT"));
        }
        tracker.api_ = &session.api();
        tracker.instance_ = session.instance_handle();
        tracker.desc_ = desc;
        tracker.motion_range_ = instance.features().hand_joints_motion_range;
        return tracker;
    }

    Expected<HandState> HandTracker::locate(const Space &base, i64 time) const {
        XrHandJointsMotionRangeInfoEXT range_info{XR_TYPE_HAND_JOINTS_MOTION_RANGE_INFO_EXT};
        range_info.handJointsMotionRange = desc_.motion_range == HandMotionRange::ConformingToController ? XR_HAND_JOINTS_MOTION_RANGE_CONFORMING_TO_CONTROLLER_EXT
                                                                                                          : XR_HAND_JOINTS_MOTION_RANGE_UNOBSTRUCTED_EXT;
        XrHandJointsLocateInfoEXT locate{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        locate.baseSpace = base.handle();
        locate.time = time;
        if (motion_range_) {
            locate.next = &range_info;
        }

        std::array<XrHandJointLocationEXT, hand_joint_count> locations{};
        std::array<XrHandJointVelocityEXT, hand_joint_count> velocities{};
        XrHandJointVelocitiesEXT velocity_out{XR_TYPE_HAND_JOINT_VELOCITIES_EXT};
        velocity_out.jointCount = hand_joint_count;
        velocity_out.jointVelocities = velocities.data();
        XrHandTrackingDataSourceStateEXT source_out{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT};

        XrHandJointLocationsEXT out{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        out.jointCount = hand_joint_count;
        out.jointLocations = locations.data();
        // Output chain: velocities (if wanted), then the data-source state (if available).
        void **tail = &out.next;
        if (desc_.velocities) {
            *tail = &velocity_out;
            tail = &velocity_out.next;
        }
        if (data_source_) {
            *tail = &source_out;
        }

        if (const XrResult result = locate_(handle_, &locate, &out); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrLocateHandJointsEXT"));
        }

        HandState state;
        state.active = out.isActive == XR_TRUE;
        if (data_source_ && state.active) {
            state.source = source_out.dataSource == XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT ? HandDataSource::Controller : HandDataSource::Unobstructed;
        }
        if (!state.active) {
            return state;
        }
        for (u32 i = 0; i < hand_joint_count; ++i) {
            HandJointPose &joint = state.joints[i];
            const XrHandJointLocationEXT &location = locations[i];
            joint.pose = pose_from(location.pose);
            joint.radius = location.radius;
            joint.position_valid = (location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
            joint.orientation_valid = (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
            joint.position_tracked = (location.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0;
            joint.orientation_tracked = (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) != 0;
            if (desc_.velocities) {
                const XrHandJointVelocityEXT &velocity = velocities[i];
                joint.velocity_valid = (velocity.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) != 0 && (velocity.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) != 0;
                if (joint.velocity_valid) {
                    joint.linear_velocity = glm::vec3(velocity.linearVelocity.x, velocity.linearVelocity.y, velocity.linearVelocity.z);
                    joint.angular_velocity = glm::vec3(velocity.angularVelocity.x, velocity.angularVelocity.y, velocity.angularVelocity.z);
                }
            }
        }
        return state;
    }

} // namespace SFT::XR
