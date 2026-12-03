#pragma once

#include <Foundation/Foundation.hpp>

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cmath>

namespace SFT::Engine {

    /// Turns a pad's gyroscope and accelerometer into an orientation and into aiming deltas, the same for every pad that has
    /// the sensors (DualSense, Switch Pro, Joy-Con, Steam Deck / Controller): a Mahony complementary filter, with the gyroscope's
    /// resting drift measured and removed while the pad is still.
    ///
    /// Axes follow SDL's gamepad convention, controller held in front of you: +X right, +Y up, +Z toward you; the gyroscope in rad/s,
    /// the accelerometer in m/s^2, reading +9.8 along "up" at rest.
    class MotionFusion {
      public:
        struct Config {
            /// How fast the accelerometer pulls the orientation toward gravity, and how fast it learns a steady gyroscope error.
            f32 proportional_gain = 2.0f;
            f32 integral_gain = 0.02f;
            /// Below this angular speed (rad/s) the pad counts as still, and its drift is measured.
            f32 still_threshold = 0.06f;
            /// How long it has to be still before the drift estimate is updated, in seconds.
            f32 still_seconds = 0.25f;
        };

        MotionFusion() noexcept = default;
        explicit MotionFusion(const Config &config) noexcept : config_(config) {}

        void reset() noexcept {
            orientation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            integral_ = glm::vec3{0.0f};
            bias_ = glm::vec3{0.0f};
            still_time_ = 0.0f;
            still_sum_ = glm::vec3{0.0f};
            still_count_ = 0;
            corrected_ = glm::vec3{0.0f};
            last_rate_ = glm::vec3{0.0f};
            gravity_in_body_ = glm::vec3{0.0f, 1.0f, 0.0f};
        }

        /// One sample. `delta_seconds` is the time since the previous one.
        void update(glm::vec3 gyro, glm::vec3 accel, f32 delta_seconds) noexcept {
            if (!(delta_seconds > 0.0f) || !std::isfinite(delta_seconds)) {
                return;
            }
            // Drift: while the pad is still, the gyroscope's average is its error.
            if (glm::length(gyro) < config_.still_threshold) {
                still_time_ += delta_seconds;
                still_sum_ += gyro;
                ++still_count_;
                if (still_time_ >= config_.still_seconds && still_count_ > 0) {
                    const glm::vec3 average = still_sum_ / static_cast<f32>(still_count_);
                    bias_ += (average - bias_) * 0.2f;
                    still_time_ = 0.0f;
                    still_sum_ = glm::vec3{0.0f};
                    still_count_ = 0;
                }
            } else {
                still_time_ = 0.0f;
                still_sum_ = glm::vec3{0.0f};
                still_count_ = 0;
            }

            glm::vec3 omega = gyro - bias_;
            // What the player did, before the accelerometer's pull toward level: aiming is made from this.
            last_rate_ = omega;
            // Gravity in the pad's frame, as the current orientation says it is, against what the accelerometer measures.
            const glm::vec3 estimated_up = glm::conjugate(orientation_) * glm::vec3{0.0f, 1.0f, 0.0f};
            gravity_in_body_ = estimated_up;
            const f32 magnitude = glm::length(accel);
            // The accelerometer only counts when it is mostly measuring gravity (not a shake).
            if (magnitude > 4.0f && magnitude < 16.0f) {
                const glm::vec3 measured_up = accel / magnitude;
                const glm::vec3 error = glm::cross(measured_up, estimated_up);
                integral_ += error * (config_.integral_gain * delta_seconds);
                omega += error * config_.proportional_gain + integral_;
            }
            corrected_ = omega;
            const glm::quat rate(0.0f, omega.x, omega.y, omega.z);
            orientation_ += (orientation_ * rate) * (0.5f * delta_seconds);
            orientation_ = glm::normalize(orientation_);
        }

        /// The pad's orientation relative to where it was when gravity first said which way up is, as a rotation from the
        /// pad's frame to the world's (+Y up).
        [[nodiscard]] glm::quat orientation() const noexcept { return orientation_; }
        /// The gyroscope's resting error, rad/s.
        [[nodiscard]] glm::vec3 gyro_bias() const noexcept { return bias_; }

        /// Aiming from the gyroscope: `x` is the yaw and `y` the pitch to turn through this sample, in radians, positive turning
        /// right and up. Yaw is measured around the gravity axis, so it stays a turn of the view however the pad is tilted
        /// ("player space"); `local` uses the pad's own up axis instead.
        [[nodiscard]] glm::vec2 aim_delta(f32 delta_seconds, bool local = false) const noexcept {
            const glm::vec3 axis = local ? glm::vec3{0.0f, 1.0f, 0.0f} : gravity_in_body_;
            // The gyroscope without the accelerometer's correction, which would turn the view whenever gravity pulled it level.
            const f32 yaw_rate = glm::dot(last_rate_, axis);
            return glm::vec2{-yaw_rate * delta_seconds, last_rate_.x * delta_seconds};
        }

      private:
        Config config_{};
        glm::quat orientation_{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 integral_{0.0f};
        glm::vec3 bias_{0.0f};
        glm::vec3 corrected_{0.0f};
        glm::vec3 last_rate_{0.0f};
        glm::vec3 gravity_in_body_{0.0f, 1.0f, 0.0f};
        f32 still_time_ = 0.0f;
        glm::vec3 still_sum_{0.0f};
        u32 still_count_ = 0;
    };

} // namespace SFT::Engine
