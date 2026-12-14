#pragma once

#include <Gaze/Types.hpp>

namespace SFT::Gaze {

    /// The One Euro filter (Casiez et al.): a low-pass filter whose cutoff rises with the signal's speed, so a gaze at rest is steady and a saccade is
    /// followed without lag. Works on any glm vector.
    struct OneEuroParams {
        /// Cutoff at rest, hertz. Lower is steadier.
        f32 min_cutoff_hz = 1.2f;
        /// How fast the cutoff grows with speed (per unit of direction change per second). Gaze moves up to ~15 rad/s in a saccade, so this is far higher
        /// than the value suited to a mouse; at rest the cutoff stays at `min_cutoff_hz`.
        f32 beta = 3.0f;
        /// Cutoff of the speed estimate itself, hertz. High enough that a saccade is recognised within a sample or two.
        f32 derivative_cutoff_hz = 10.0f;
    };

    class OneEuroFilter3 {
      public:
        /// Creates a filter with the given tuning; it adopts the first sample it sees unchanged.
        explicit OneEuroFilter3(OneEuroParams params = {}) : params_(params) {}

        /// Filters one measurement.
        ///
        /// @param value The raw value.
        /// @param time_ns When it was measured; successive calls must not go backwards.
        ///
        /// @return The filtered value. The first call returns `value` unchanged.
        [[nodiscard]] glm::vec3 filter(glm::vec3 value, i64 time_ns) noexcept;

        /// Forgets the history (after a source change or a long gap).
        /// Forgets history so the next sample passes through unfiltered. Call after a tracking loss or a source switch.
        void reset() noexcept { initialized_ = false; }

        /// True once a sample has been filtered since construction or the last `reset`.
        [[nodiscard]] bool initialized() const noexcept { return initialized_; }

        /// Retunes the filter live; takes effect on the next sample and keeps the current filtered state.
        void set_params(OneEuroParams params) noexcept { params_ = params; }

      private:
        OneEuroParams params_;
        bool initialized_ = false;
        glm::vec3 value_{0.0f};
        glm::vec3 derivative_{0.0f};
        i64 time_ns_ = 0;
    };

    /// Velocity thresholds, degrees per second.
    struct ClassifierParams {
        /// Above this the eye is in a saccade; it stays one until it drops below `saccade_exit_dps`.
        f32 saccade_enter_dps = 100.0f;
        f32 saccade_exit_dps = 70.0f;
        /// Below this the eye is fixating; it stays fixating until it passes `fixation_exit_dps`.
        f32 fixation_enter_dps = 20.0f;
        f32 fixation_exit_dps = 30.0f;
        /// A gap in valid samples shorter than this is a blink; longer is tracking lost.
        i64 blink_max_ns = 400'000'000;
    };

    /// What the classifier concluded about a sample.
    struct EyeMotion {
        EyeState state = EyeState::Lost;
        /// Angular speed of the gaze, degrees per second.
        f32 velocity_dps = 0.0f;
        /// How long the current fixation has lasted, seconds (0 outside a fixation).
        f32 fixation_duration_s = 0.0f;
    };

    /// Labels each sample fixation / saccade / pursuit / blink / lost from the angular velocity between samples, with hysteresis so the state does not
    /// chatter around a threshold.
    class MotionClassifier {
      public:
        /// Creates a classifier (fixation / saccade / pursuit / blink) with the given velocity thresholds.
        explicit MotionClassifier(ClassifierParams params = {}) : params_(params) {}

        /// Feeds one measurement.
        ///
        /// @param valid Whether the sample is usable.
        /// @param blink Whether the source says the eyes are closed.
        /// @param direction The gaze direction (any length; normalized inside); ignored when `valid` is false.
        /// @param time_ns When it was measured.
        ///
        /// @return The classification as of this sample.
        [[nodiscard]] EyeMotion update(bool valid, bool blink, glm::vec3 direction, i64 time_ns) noexcept;

        /// Clears the state machine (current class, fixation start) but keeps the thresholds.
        void reset() noexcept { *this = MotionClassifier(params_); }

      private:
        ClassifierParams params_;
        EyeState state_ = EyeState::Lost;
        bool have_direction_ = false;
        glm::vec3 last_direction_{0.0f, 0.0f, -1.0f};
        i64 last_time_ns_ = 0;
        bool have_valid_ = false;
        i64 last_valid_ns_ = 0;
        bool fixation_started_ = false;
        i64 fixation_start_ns_ = 0;
        f32 velocity_dps_ = 0.0f;
    };

} // namespace SFT::Gaze
