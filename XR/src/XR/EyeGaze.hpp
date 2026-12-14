#pragma once

// A headset's eye tracker as a `Gaze::Provider`, through `XR_EXT_eye_gaze_interaction`: a pose action bound to the runtime's `/user/eyes_ext/input/gaze_ext/pose`
// whose space is located each frame. The same `Gaze::Service` that serves a display tracker then serves the headset, so game and rendering code reads one
// gaze whichever device produced it. Vendor extensions with per-eye data (Meta, Android XR) get providers of their own that register with the same service.

#include <XR/Input.hpp>
#include <XR/Time.hpp>

#include <Gaze/Provider.hpp>

namespace SFT::XR {

    /// The engine's gaze action, declared on an `InputBuilder` before it is attached.
    struct EyeGazeActions {
        ActionSetId set;
        ActionId gaze;
        /// True once the gaze action was declared (the runtime supports `XR_EXT_eye_gaze_interaction` and it is enabled).
        [[nodiscard]] bool declared() const noexcept { return gaze.valid(); }
    };

    /// Declares the gaze pose action and its binding. Always safe to call: on a runtime without `XR_EXT_eye_gaze_interaction` the profile is skipped at attach
    /// (`AttachReport::skipped_profiles`) and the provider reports itself unavailable.
    ///
    /// @param builder The builder the game's other actions are declared on.
    ///
    /// @return The ids to hand to `OpenXrGazeProvider`.
    EyeGazeActions declare_eye_gaze(InputBuilder &builder);

    /// Reads the headset's gaze. Owned by whoever runs the frame loop: call `set_frame_time` after each `Session::wait_frame`, and register the provider with
    /// a `Gaze::Service` (priority above a display tracker's).
    class OpenXrGazeProvider final : public Gaze::Provider {
      public:
        /// Creates the provider.
        ///
        /// @param input The attached input; must outlive the provider.
        /// @param actions From `declare_eye_gaze`, declared before `input` was attached.
        /// @param base The space gaze is located in (the reference space the frame renders in); must outlive the provider.
        /// @param supported `SystemInfo::eye_gaze_interaction`: the runtime says the headset has usable eye tracking.
        OpenXrGazeProvider(Input &input, EyeGazeActions actions, const Space &base, bool supported);

        [[nodiscard]] std::string_view name() const override { return "OpenXR eye gaze"; }
        [[nodiscard]] Gaze::SourceKind kind() const override { return Gaze::SourceKind::HeadsetOpenXr; }
        [[nodiscard]] Gaze::Capabilities capabilities() const override;
        [[nodiscard]] Gaze::ProviderStatus status() const override { return status_; }
        void start() override;
        void stop() override;
        void poll(i64 now_ns, std::vector<Gaze::GazeSample> &out) override;

        /// The time to locate the gaze at: `FrameState::predicted_display_time` of the frame being prepared. Without a frame time, `poll` produces nothing.
        ///
        /// @param display_time Runtime time, nanoseconds.
        void set_frame_time(i64 display_time) noexcept { frame_time_ = display_time; }

        /// With a converter the sample's timestamp is when the eyes were measured (`XrEyeGazeSampleTimeEXT` converted to the engine clock) instead of when the
        /// poll happened, so `GazeState::age_ns` and latency compensation see the tracker's real latency. Without one (or if conversion fails) the poll time is used.
        ///
        /// @param converter Must outlive the provider; null clears it.
        void set_time_converter(const TimeConverter *converter) noexcept { converter_ = converter; }

        /// When the eyes were last measured (runtime time), as reported by `XrEyeGazeSampleTimeEXT`; 0 before the first sample.
        [[nodiscard]] i64 last_sample_time() const noexcept { return last_sample_time_; }

      private:
        Input *input_ = nullptr;
        EyeGazeActions actions_;
        const Space *base_ = nullptr;
        bool supported_ = false;
        Gaze::ProviderStatus status_ = Gaze::ProviderStatus::Stopped;
        Space gaze_space_;
        i64 frame_time_ = 0;
        i64 last_sample_time_ = 0;
        const TimeConverter *converter_ = nullptr;
        bool delivered_this_frame_ = false;
        i64 delivered_frame_time_ = 0;
    };

} // namespace SFT::XR
