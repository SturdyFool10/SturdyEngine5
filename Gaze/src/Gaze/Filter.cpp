#include <Gaze/Filter.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace SFT::Gaze {

    namespace {

        [[nodiscard]] f32 smoothing_factor(f32 dt_s, f32 cutoff_hz) noexcept {
            const f32 tau = 1.0f / (2.0f * std::numbers::pi_v<f32> * std::max(cutoff_hz, 1e-3f));
            return 1.0f / (1.0f + tau / dt_s);
        }

    } // namespace

    glm::vec3 OneEuroFilter3::filter(glm::vec3 value, i64 time_ns) noexcept {
        if (!initialized_) {
            initialized_ = true;
            value_ = value;
            derivative_ = glm::vec3(0.0f);
            time_ns_ = time_ns;
            return value_;
        }
        const f32 dt_s = static_cast<f32>(time_ns - time_ns_) * 1e-9f;
        if (!(dt_s > 1e-6f)) {
            return value_; // a repeated or out-of-order timestamp carries no new information
        }
        time_ns_ = time_ns;
        const glm::vec3 raw_derivative = (value - value_) / dt_s;
        derivative_ += smoothing_factor(dt_s, params_.derivative_cutoff_hz) * (raw_derivative - derivative_);
        const f32 cutoff = params_.min_cutoff_hz + params_.beta * glm::length(derivative_);
        value_ += smoothing_factor(dt_s, cutoff) * (value - value_);
        return value_;
    }

    EyeMotion MotionClassifier::update(bool valid, bool blink, glm::vec3 direction, i64 time_ns) noexcept {
        EyeMotion motion;
        if (!valid || blink) {
            // A short loss right after good data is a blink (the lid hides the pupil); a long one is tracking lost.
            const bool recently_valid = have_valid_ && (time_ns - last_valid_ns_) <= params_.blink_max_ns;
            state_ = (blink || recently_valid) ? EyeState::Blink : EyeState::Lost;
            fixation_started_ = false;
            velocity_dps_ = 0.0f;
            motion.state = state_;
            return motion;
        }

        const f32 length = glm::length(direction);
        const glm::vec3 unit = length > 1e-6f ? direction / length : glm::vec3(0.0f, 0.0f, -1.0f);
        f32 velocity = 0.0f;
        if (have_direction_ && time_ns > last_time_ns_) {
            const f32 angle = std::acos(std::clamp(glm::dot(unit, last_direction_), -1.0f, 1.0f));
            velocity = glm::degrees(angle) / (static_cast<f32>(time_ns - last_time_ns_) * 1e-9f);
        }
        // A sample right after a blink or a loss has no reliable predecessor to measure speed against; it starts a fresh fixation.
        const bool resumed = state_ == EyeState::Blink || state_ == EyeState::Lost || !have_direction_;
        have_direction_ = true;
        last_direction_ = unit;
        last_time_ns_ = time_ns;
        last_valid_ns_ = time_ns;
        have_valid_ = true;
        velocity_dps_ = velocity;

        EyeState next = state_;
        if (resumed) {
            next = EyeState::Fixation;
        } else if (state_ == EyeState::Saccade) {
            if (velocity < params_.saccade_exit_dps) {
                next = velocity < params_.fixation_enter_dps ? EyeState::Fixation : EyeState::Pursuit;
            }
        } else if (velocity >= params_.saccade_enter_dps) {
            next = EyeState::Saccade;
        } else if (state_ == EyeState::Fixation) {
            if (velocity > params_.fixation_exit_dps) {
                next = EyeState::Pursuit;
            }
        } else if (velocity < params_.fixation_enter_dps) {
            next = EyeState::Fixation;
        }
        if (next == EyeState::Fixation && (state_ != EyeState::Fixation || !fixation_started_)) {
            fixation_start_ns_ = time_ns;
            fixation_started_ = true;
        } else if (next != EyeState::Fixation) {
            fixation_started_ = false;
        }
        state_ = next;

        motion.state = state_;
        motion.velocity_dps = velocity;
        motion.fixation_duration_s = state_ == EyeState::Fixation && fixation_started_ ? static_cast<f32>(time_ns - fixation_start_ns_) * 1e-9f : 0.0f;
        return motion;
    }

} // namespace SFT::Gaze
