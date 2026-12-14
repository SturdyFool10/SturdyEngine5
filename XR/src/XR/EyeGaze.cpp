#include <XR/EyeGaze.hpp>

#include <Foundation/Foundation.hpp>

namespace SFT::XR {

    EyeGazeActions declare_eye_gaze(InputBuilder &builder) {
        EyeGazeActions actions;
        actions.set = builder.add_action_set("sturdy-gaze", "Eye gaze", 0);
        ActionDesc desc;
        desc.name = "gaze";
        desc.localized_name = "Gaze";
        desc.type = ActionType::Pose;
        actions.gaze = builder.add_action(actions.set, desc);

        InteractionProfile profile;
        profile.path = "/interaction_profiles/ext/eye_gaze_interaction";
        profile.required_extension = XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME;
        profile.bindings.push_back(Binding{actions.gaze, "/user/eyes_ext/input/gaze_ext/pose"});
        builder.add_profile(std::move(profile));
        return actions;
    }

    OpenXrGazeProvider::OpenXrGazeProvider(Input &input, EyeGazeActions actions, const Space &base, bool supported)
        : input_(&input), actions_(actions), base_(&base), supported_(supported) {}

    Gaze::Capabilities OpenXrGazeProvider::capabilities() const {
        Gaze::Capabilities capabilities;
        capabilities.origin_3d = true;
        capabilities.user_presence = false;
        return capabilities;
    }

    void OpenXrGazeProvider::start() {
        if (status_ == Gaze::ProviderStatus::Running) {
            return;
        }
        if (!supported_ || !actions_.declared() || !input_->valid()) {
            // No eye tracking on this headset (or the action was never attached): nothing will change that for this session.
            status_ = Gaze::ProviderStatus::Unavailable;
            return;
        }
        auto space = input_->create_action_space(actions_.gaze);
        if (!space) {
            Foundation::log_warn("OpenXR eye gaze: could not create the gaze space: {}", space.error().message);
            status_ = Gaze::ProviderStatus::Failed;
            return;
        }
        gaze_space_ = std::move(*space);
        status_ = Gaze::ProviderStatus::Running;
    }

    void OpenXrGazeProvider::stop() {
        gaze_space_ = Space{};
        status_ = Gaze::ProviderStatus::Stopped;
    }

    void OpenXrGazeProvider::poll(i64 now_ns, std::vector<Gaze::GazeSample> &out) {
        if (status_ != Gaze::ProviderStatus::Running || frame_time_ == 0) {
            return;
        }
        // One measurement per frame time: a second poll for the same frame would just repeat it.
        if (delivered_this_frame_ && delivered_frame_time_ == frame_time_) {
            return;
        }
        delivered_this_frame_ = true;
        delivered_frame_time_ = frame_time_;

        Gaze::GazeSample sample;
        sample.source = Gaze::SourceKind::HeadsetOpenXr;
        sample.space = Gaze::Space::Tracking;
        sample.timestamp_ns = now_ns;

        const auto active = input_->pose_active(actions_.gaze);
        if (!active || !*active) {
            out.push_back(sample); // invalid: the eyes are not tracked (headset off, not calibrated, user not present)
            return;
        }
        const auto location = gaze_space_.locate(*base_, frame_time_, true);
        if (!location || !location->usable()) {
            out.push_back(sample);
            return;
        }
        last_sample_time_ = location->sample_time;
        // The measurement's own time, on the engine clock, when the runtime can convert it and the answer is plausible (not in the future, not seconds old).
        if (converter_ != nullptr && location->sample_time != 0) {
            if (const auto measured = converter_->to_engine_ns(location->sample_time); measured && *measured <= now_ns && now_ns - *measured < 2'000'000'000) {
                sample.timestamp_ns = *measured;
            }
        }

        // The gaze pose looks along its own -Z; its position is the point between the eyes.
        const glm::vec3 direction = glm::normalize(glm::normalize(location->pose.orientation) * glm::vec3(0.0f, 0.0f, -1.0f));
        sample.valid = true;
        sample.confidence = location->orientation_tracked ? 1.0f : 0.5f;
        sample.combined.valid = true;
        sample.combined.direction = direction;
        sample.combined.origin = location->position_valid ? location->pose.position : glm::vec3(0.0f);
        out.push_back(sample);
    }

} // namespace SFT::XR
