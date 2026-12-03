#include <Engine/TouchGestures.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace SFT::Engine {

    namespace {

        [[nodiscard]] f32 distance_between(f32 ax, f32 ay, f32 bx, f32 by) noexcept {
            return std::hypot(bx - ax, by - ay);
        }

        /// An angle difference wrapped to -pi..pi.
        [[nodiscard]] f32 wrap(f32 angle) noexcept {
            constexpr f32 pi = std::numbers::pi_v<f32>;
            while (angle > pi) {
                angle -= 2.0f * pi;
            }
            while (angle < -pi) {
                angle += 2.0f * pi;
            }
            return angle;
        }

    } // namespace

    void TouchGestureRecognizer::reset() noexcept {
        tracks_.clear();
        mode_ = Mode::Idle;
        long_press_sent_ = false;
        last_tap_time_ = -1.0e9f;
        last_tap_count_ = 0;
    }

    void TouchGestureRecognizer::update(std::span<const GestureFinger> fingers, f32 delta_seconds, std::vector<Gesture> &out) {
        const f32 dt = std::max(delta_seconds, 1.0e-4f);
        clock_ += dt;

        // Move the tracks: new fingers, motion (with a smoothed speed), and the fingers that lifted this tick.
        std::vector<GestureFinger> lifted;
        bool started = false;
        for (const GestureFinger &finger : fingers) {
            if (finger.just_pressed && finger.down) {
                tracks_[finger.id] = Track{finger.x, finger.y, finger.x, finger.y, finger.x, finger.y, 0.0f, 0.0f, clock_};
                started = true;
            } else if (finger.down) {
                if (const auto found = tracks_.find(finger.id); found != tracks_.end()) {
                    Track &track = found->second;
                    const f32 vx = (finger.x - track.x) / dt;
                    const f32 vy = (finger.y - track.y) / dt;
                    track.vx = track.vx * 0.6f + vx * 0.4f;
                    track.vy = track.vy * 0.6f + vy * 0.4f;
                    track.prev_x = track.x;
                    track.prev_y = track.y;
                    track.x = finger.x;
                    track.y = finger.y;
                }
            }
            if (finger.just_released || (!finger.down && !finger.just_pressed)) {
                if (tracks_.contains(finger.id)) {
                    lifted.push_back(finger);
                }
            }
        }
        (void)started;

        const auto lift = [&](const GestureFinger &finger) { return tracks_.find(finger.id); };

        // A cancelled touch (a palm, a system gesture) ends whatever it was part of without a tap or a swipe.
        for (const GestureFinger &finger : lifted) {
            if (finger.cancelled) {
                if (mode_ == Mode::Panning) {
                    const Track &track = tracks_[finger.id];
                    out.push_back(Gesture{.kind = GestureKind::PanEnd, .x = track.x, .y = track.y, .fingers = 1});
                }
                tracks_.erase(finger.id);
                mode_ = tracks_.empty() ? Mode::Idle : Mode::Ignored;
            }
        }
        lifted.erase(std::remove_if(lifted.begin(), lifted.end(), [&](const GestureFinger &f) { return f.cancelled; }), lifted.end());

        // Which fingers are down now.
        std::vector<u64> active;
        for (const auto &[id, track] : tracks_) {
            const bool lifted_now = std::any_of(lifted.begin(), lifted.end(), [&](const GestureFinger &f) { return f.id == id; });
            if (!lifted_now) {
                active.push_back(id);
            }
        }

        // -- A second finger turns a one-finger touch into a pinch / twist --
        if (active.size() == 2 && mode_ != Mode::Multi && mode_ != Mode::Ignored) {
            if (mode_ == Mode::Panning) {
                const Track &first = tracks_[active[0]];
                out.push_back(Gesture{.kind = GestureKind::PanEnd, .x = first.x, .y = first.y, .fingers = 1});
            }
            pair_[0] = active[0];
            pair_[1] = active[1];
            const Track &a = tracks_[pair_[0]];
            const Track &b = tracks_[pair_[1]];
            pair_start_distance_ = std::max(distance_between(a.x, a.y, b.x, b.y), 1.0f);
            pair_start_angle_ = std::atan2(b.y - a.y, b.x - a.x);
            pair_scale_ = 1.0f;
            pair_rotation_ = 0.0f;
            pair_start_time_ = std::min(a.down_time, b.down_time);
            pair_travel_ = 0.0f;
            mode_ = Mode::Multi;
        } else if (active.size() > 2) {
            mode_ = Mode::Ignored;
        }

        if (mode_ == Mode::Multi) {
            const auto ia = tracks_.find(pair_[0]);
            const auto ib = tracks_.find(pair_[1]);
            const bool a_lifted = std::any_of(lifted.begin(), lifted.end(), [&](const GestureFinger &f) { return f.id == pair_[0]; });
            const bool b_lifted = std::any_of(lifted.begin(), lifted.end(), [&](const GestureFinger &f) { return f.id == pair_[1]; });
            if (ia != tracks_.end() && ib != tracks_.end()) {
                const Track &a = ia->second;
                const Track &b = ib->second;
                const f32 cx = (a.x + b.x) * 0.5f;
                const f32 cy = (a.y + b.y) * 0.5f;
                pair_travel_ = std::max({pair_travel_, distance_between(a.x, a.y, a.start_x, a.start_y), distance_between(b.x, b.y, b.start_x, b.start_y)});
                if (!a_lifted && !b_lifted) {
                    const f32 scale = distance_between(a.x, a.y, b.x, b.y) / pair_start_distance_;
                    const f32 rotation = wrap(std::atan2(b.y - a.y, b.x - a.x) - pair_start_angle_);
                    if (std::fabs(scale - pair_scale_) > 1.0e-4f) {
                        out.push_back(Gesture{.kind = GestureKind::Pinch, .x = cx, .y = cy, .scale = scale, .scale_delta = scale - pair_scale_, .rotation = rotation, .fingers = 2});
                        pair_scale_ = scale;
                    }
                    if (std::fabs(rotation) > config_.rotate_threshold && std::fabs(rotation - pair_rotation_) > 1.0e-4f) {
                        out.push_back(Gesture{.kind = GestureKind::Rotate, .x = cx, .y = cy, .scale = scale, .rotation = rotation, .rotation_delta = rotation - pair_rotation_, .fingers = 2});
                        pair_rotation_ = rotation;
                    }
                } else if (clock_ - pair_start_time_ <= config_.tap_max_seconds && pair_travel_ <= config_.tap_max_distance && std::fabs(pair_scale_ - 1.0f) < 0.1f) {
                    out.push_back(Gesture{.kind = GestureKind::TwoFingerTap, .x = cx, .y = cy, .fingers = 2});
                }
            }
            if (a_lifted || b_lifted) {
                mode_ = Mode::Ignored; // the other finger does nothing until everything lifts
            }
        }

        // -- One finger: tap, long press, pan, swipe --
        if (mode_ == Mode::Idle && active.size() == 1) {
            mode_ = Mode::Pending;
            long_press_sent_ = false;
        }
        if (mode_ == Mode::Pending || mode_ == Mode::Panning) {
            if (active.size() == 1) {
                Track &track = tracks_[active[0]];
                const f32 moved = distance_between(track.x, track.y, track.start_x, track.start_y);
                if (mode_ == Mode::Pending) {
                    if (moved >= config_.pan_start_distance) {
                        mode_ = Mode::Panning;
                        out.push_back(Gesture{.kind = GestureKind::PanBegin, .x = track.start_x, .y = track.start_y, .fingers = 1});
                    } else if (!long_press_sent_ && clock_ - track.down_time >= config_.long_press_seconds) {
                        long_press_sent_ = true;
                        out.push_back(Gesture{.kind = GestureKind::LongPress, .x = track.x, .y = track.y, .fingers = 1});
                    }
                }
                if (mode_ == Mode::Panning) {
                    // The finger's step this tick; the speed is the smoothed one.
                    const f32 step_x = track.x - track.prev_x;
                    const f32 step_y = track.y - track.prev_y;
                    if (step_x != 0.0f || step_y != 0.0f) {
                        out.push_back(Gesture{.kind = GestureKind::Pan, .x = track.x, .y = track.y, .dx = step_x, .dy = step_y, .vx = track.vx, .vy = track.vy, .fingers = 1});
                    }
                    track.prev_x = track.x;
                    track.prev_y = track.y;
                }
            } else if (active.empty() && !lifted.empty()) {
                const GestureFinger &finger = lifted.front();
                if (const auto found = lift(finger); found != tracks_.end()) {
                    const Track &track = found->second;
                    if (mode_ == Mode::Panning) {
                        out.push_back(Gesture{.kind = GestureKind::PanEnd, .x = finger.x, .y = finger.y, .vx = track.vx, .vy = track.vy, .fingers = 1});
                        if (std::hypot(track.vx, track.vy) >= config_.swipe_min_speed) {
                            out.push_back(Gesture{.kind = GestureKind::Swipe, .x = finger.x, .y = finger.y, .vx = track.vx, .vy = track.vy, .fingers = 1});
                        }
                    } else if (clock_ - track.down_time <= config_.tap_max_seconds && distance_between(finger.x, finger.y, track.start_x, track.start_y) <= config_.tap_max_distance) {
                        const bool again = clock_ - last_tap_time_ <= config_.multi_tap_seconds &&
                                           distance_between(finger.x, finger.y, last_tap_x_, last_tap_y_) <= config_.multi_tap_distance;
                        last_tap_count_ = again ? last_tap_count_ + 1 : 1;
                        last_tap_time_ = clock_;
                        last_tap_x_ = finger.x;
                        last_tap_y_ = finger.y;
                        out.push_back(Gesture{.kind = GestureKind::Tap, .x = finger.x, .y = finger.y, .taps = last_tap_count_, .fingers = 1});
                    }
                }
                mode_ = Mode::Idle;
            }
        }

        for (const GestureFinger &finger : lifted) {
            tracks_.erase(finger.id);
        }
        if (tracks_.empty()) {
            mode_ = Mode::Idle;
        }
    }

} // namespace SFT::Engine
