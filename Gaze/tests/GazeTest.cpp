// Gaze: the One Euro filter, the fixation / saccade / blink classifier, the service that picks the best live source (headset over display over
// simulation, with failover when one goes stale), screen and view optics, window mapping, and the foveation rate map driven by gaze and eye state.

#include <Gaze/Gaze.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>

using namespace SFT::Gaze;
using SFT::f32;
using SFT::i64;
using SFT::u32;
using SFT::usize;

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    constexpr i64 ms = 1'000'000;

    glm::vec3 direction_at(f32 yaw_deg, f32 pitch_deg = 0.0f) {
        const f32 yaw = glm::radians(yaw_deg);
        const f32 pitch = glm::radians(pitch_deg);
        return glm::normalize(glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)));
    }

    GazeSample head_sample(i64 time_ns, glm::vec3 direction, bool valid = true) {
        GazeSample sample;
        sample.space = Space::Head;
        sample.valid = valid;
        sample.timestamp_ns = time_ns;
        sample.combined.valid = valid;
        sample.combined.direction = direction;
        return sample;
    }

    GazeSample screen_sample(i64 time_ns, glm::vec2 point, bool valid = true) {
        GazeSample sample;
        sample.space = Space::Screen;
        sample.valid = valid;
        sample.timestamp_ns = time_ns;
        sample.has_screen_point = true;
        sample.screen_point = point;
        return sample;
    }

    /// A deterministic pseudo-random in [-1, 1], so the noise tests are repeatable.
    f32 noise(u32 &state) {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>((state >> 8) & 0xFFFF) / 32768.0f - 1.0f;
    }

    f32 angle_deg(glm::vec3 a, glm::vec3 b) { return angle_between_deg(a, b); }

} // namespace

int main() {
    // ---- the One Euro filter: steady at rest, quick on a jump ----
    {
        OneEuroFilter3 filter;
        u32 seed = 7;
        const glm::vec3 truth(0.2f, -0.1f, -1.0f);
        f32 raw_error = 0.0f;
        f32 filtered_error = 0.0f;
        glm::vec3 last;
        for (int i = 0; i < 240; ++i) {
            const glm::vec3 measured = truth + glm::vec3(noise(seed), noise(seed), noise(seed)) * 0.01f;
            last = filter.filter(measured, i * 8 * ms); // 125 Hz
            if (i >= 60) {
                raw_error += glm::length(measured - truth);
                filtered_error += glm::length(last - truth);
            }
        }
        check(filtered_error < raw_error * 0.5f, "at rest the filter removes at least half of the sensor noise");

        // A jump (a saccade) is followed within a handful of samples: the cutoff rises with speed.
        const glm::vec3 jump = truth + glm::vec3(0.5f, 0.0f, 0.0f);
        glm::vec3 after;
        i64 t = 240 * 8 * ms;
        for (int i = 0; i < 6; ++i) {
            after = filter.filter(jump, t);
            t += 8 * ms;
        }
        check(glm::length(after - jump) < 0.08f, "after a jump the filter has caught up within six samples");

        OneEuroFilter3 fresh;
        check(fresh.filter(glm::vec3(1, 2, 3), 5) == glm::vec3(1, 2, 3), "the first measurement passes through unchanged");
        check(fresh.filter(glm::vec3(9, 9, 9), 5) == glm::vec3(1, 2, 3), "a repeated timestamp carries no new information");
        fresh.reset();
        check(!fresh.initialized(), "reset forgets the history");
    }

    // ---- the classifier ----
    {
        MotionClassifier classifier;
        i64 t = 0;
        EyeMotion m;
        // Fixating: tiny movements.
        for (int i = 0; i < 20; ++i) {
            m = classifier.update(true, false, direction_at(0.0f, 0.02f * static_cast<f32>(i % 2)), t);
            t += 8 * ms;
        }
        check(m.state == EyeState::Fixation && m.fixation_duration_s > 0.1f, "a still eye is a fixation that has lasted a while");

        // A saccade: 10 degrees in one 8 ms sample is 1250 deg/s.
        m = classifier.update(true, false, direction_at(10.0f), t);
        t += 8 * ms;
        check(m.state == EyeState::Saccade && m.velocity_dps > 1000.0f && m.fixation_duration_s == 0.0f, "a jump is a saccade and ends the fixation");

        // Back to rest: leaves the saccade, begins a new fixation whose clock restarts.
        for (int i = 0; i < 10; ++i) {
            m = classifier.update(true, false, direction_at(10.0f), t);
            t += 8 * ms;
        }
        check(m.state == EyeState::Fixation && m.fixation_duration_s < 0.15f, "the eye settles into a new fixation with a fresh clock");

        // Hysteresis: 25 deg/s is between the enter (20) and exit (30) thresholds, so a fixation stays a fixation.
        MotionClassifier steady;
        i64 u = 0;
        f32 yaw = 0.0f;
        for (int i = 0; i < 12; ++i) {
            m = steady.update(true, false, direction_at(0.0f), u);
            u += 8 * ms;
        }
        for (int i = 0; i < 12; ++i) {
            yaw += 25.0f * 0.008f; // 25 deg/s
            m = steady.update(true, false, direction_at(yaw), u);
            u += 8 * ms;
        }
        check(m.state == EyeState::Fixation, "a speed inside the hysteresis band does not break a fixation");
        // 60 deg/s is above the exit threshold and below the saccade one: pursuit.
        for (int i = 0; i < 12; ++i) {
            yaw += 60.0f * 0.008f;
            m = steady.update(true, false, direction_at(yaw), u);
            u += 8 * ms;
        }
        check(m.state == EyeState::Pursuit, "a steady 60 deg/s is smooth pursuit");

        // Blink versus lost.
        MotionClassifier blinks;
        i64 v = 0;
        for (int i = 0; i < 5; ++i) {
            (void)blinks.update(true, false, direction_at(0.0f), v);
            v += 8 * ms;
        }
        check(blinks.update(false, false, direction_at(0.0f), v).state == EyeState::Blink, "a short loss of tracking right after good data is a blink");
        check(blinks.update(true, true, direction_at(0.0f), v + 8 * ms).state == EyeState::Blink, "a sample flagged as a blink is a blink");
        check(blinks.update(false, false, direction_at(0.0f), v + 900 * ms).state == EyeState::Lost, "a long loss is tracking lost");
        const EyeMotion resumed = blinks.update(true, false, direction_at(20.0f), v + 1000 * ms);
        check(resumed.state == EyeState::Fixation, "the first sample after a loss is a fixation, not a saccade from the old direction");
    }

    // ---- the service: priority, staleness, failover ----
    {
        ServiceConfig config;
        config.stale_after_ns = 100 * ms;
        config.smooth = false;
        Service service(config);

        Capabilities headset_caps;
        headset_caps.origin_3d = true;
        Capabilities display_caps;
        display_caps.screen_point = true;
        auto headset = std::make_shared<PushProvider>("Headset", SourceKind::HeadsetOpenXr, headset_caps);
        auto display = std::make_shared<PushProvider>("Display", SourceKind::Display, display_caps);
        const ProviderId headset_id = service.add_provider(headset, 10);
        const ProviderId display_id = service.add_provider(display, 5);
        check(headset_id.valid() && display_id.valid() && !(headset_id == display_id), "providers get distinct ids");
        check(headset->status() == ProviderStatus::Running, "adding a provider starts it");

        i64 now = 1000 * ms;
        service.update(now);
        check(!service.snapshot().available && service.snapshot().eye_state == EyeState::Lost, "with no samples nothing is available");

        // Only the display delivers: it is used.
        display->submit(screen_sample(now, {0.25f, 0.75f}));
        service.update(now);
        GazeState state = service.snapshot();
        check(state.available && state.active == display_id && state.active_name == "Display", "with only a display tracker, it is the active source");
        check(state.sample.source == SourceKind::Display && state.sample.has_screen_point && std::fabs(state.sample.screen_point.x - 0.25f) < 1e-6f,
              "its screen point comes through");

        // The headset starts delivering: higher priority takes over.
        now += 10 * ms;
        headset->submit(head_sample(now, direction_at(5.0f)));
        display->submit(screen_sample(now, {0.3f, 0.7f}));
        service.update(now);
        state = service.snapshot();
        check(state.active == headset_id && state.sample.source == SourceKind::HeadsetOpenXr, "a live headset tracker outranks the display tracker");
        check(angle_deg(state.sample.combined.direction, direction_at(5.0f)) < 1e-3f, "the headset's direction comes through");

        // The headset goes quiet for longer than stale_after: the display takes over again.
        now += 150 * ms;
        display->submit(screen_sample(now, {0.4f, 0.6f}));
        service.update(now);
        state = service.snapshot();
        check(state.active == display_id, "when the headset's samples go stale the service fails over to the display tracker");

        // The headset reports tracking lost: not usable, even though fresh.
        now += 10 * ms;
        headset->submit(head_sample(now, direction_at(5.0f), false));
        display->submit(screen_sample(now, {0.5f, 0.5f}));
        service.update(now);
        check(service.snapshot().active == display_id, "a fresh but invalid sample does not make a source live");

        // Everything goes quiet.
        now += 500 * ms;
        service.update(now);
        state = service.snapshot();
        check(!state.available && state.eye_state == EyeState::Lost && !state.active.valid(), "when every source is stale, gaze is unavailable");

        const auto infos = service.providers();
        check(infos.size() == 2 && infos[0].priority == 10 && infos[1].priority == 5, "the providers are listed with their priorities");

        service.remove_provider(headset_id);
        check(headset->status() == ProviderStatus::Stopped && service.providers().size() == 1, "removing a provider stops it");
    }

    // ---- the service smooths, classifies, and numbers its samples ----
    {
        Service service;
        auto source = std::make_shared<PushProvider>("Source", SourceKind::External, Capabilities{});
        (void)service.add_provider(source, 1);
        u32 seed = 11;
        i64 now = 1000 * ms;
        const glm::vec3 truth = direction_at(8.0f, 3.0f);
        for (int i = 0; i < 120; ++i) {
            const glm::vec3 noisy = glm::normalize(truth + glm::vec3(noise(seed), noise(seed), noise(seed)) * 0.01f);
            source->submit(head_sample(now, noisy));
            service.update(now);
            now += 8 * ms;
        }
        const GazeState state = service.snapshot();
        check(state.eye_state == EyeState::Fixation && state.fixation_duration_s > 0.5f, "steady noisy gaze is recognised as a long fixation");
        check(angle_deg(state.sample.combined.direction, truth) < 0.4f, "the filtered gaze is close to the truth");
        check(state.sequence == 120, "every sample is counted once");
        check(state.angular_velocity_dps < 20.0f, "a fixation's measured speed stays below the fixation threshold despite sensor noise");

        // A saccade: the state follows, and the prediction extrapolates along the motion.
        for (int i = 0; i < 4; ++i) {
            source->submit(head_sample(now, direction_at(8.0f + 6.0f * static_cast<f32>(i + 1), 3.0f)));
            service.update(now);
            now += 8 * ms;
        }
        const GazeState moving = service.snapshot();
        check(moving.eye_state == EyeState::Saccade || moving.eye_state == EyeState::Pursuit, "a fast sweep is not a fixation");
        // The sweep advances 6 degrees per 8 ms sample; one sample ahead is yaw 38.
        const glm::vec3 next_sample = direction_at(38.0f, 3.0f);
        const glm::vec3 ahead = moving.predicted_direction(0.008f);
        check(angle_deg(ahead, next_sample) < angle_deg(moving.sample.combined.direction, next_sample),
              "the predicted gaze is closer to the next sample of the sweep than the last sample is");
        check(angle_deg(moving.predicted_direction(10.0f), moving.predicted_direction(0.1f)) < 1e-4f, "prediction is clamped to 100 ms");
    }

    // ---- a simulated source ----
    {
        Service service;
        auto simulated = std::make_shared<SimulatedProvider>([](i64 now) { return head_sample(now, direction_at(static_cast<f32>(now / ms % 20))); });
        (void)service.add_provider(simulated, 0);
        service.update(1000 * ms);
        service.update(1008 * ms);
        check(service.snapshot().available && service.snapshot().sample.source == SourceKind::Simulated, "a simulated provider feeds the service");
    }

    // ---- optics ----
    {
        DisplayGeometry display;
        const ViewOptics optics = optics_from_display(display);
        check(std::fabs(optics.tan_right - 0.5f * 600.0f / 650.0f) < 1e-6f, "a display subtends atan(half width / distance)");
        const glm::vec3 centre = direction_from_pixel(optics, {1280.0f, 720.0f});
        check(angle_deg(centre, glm::vec3(0, 0, -1)) < 1e-4f, "the centre pixel looks straight ahead");
        const glm::vec3 top_left = direction_from_pixel(optics, {0.0f, 0.0f});
        check(top_left.x < 0.0f && top_left.y > 0.0f, "the top-left pixel is left and up (+Y up, pixel y down)");
        const auto back = pixel_from_direction(optics, direction_from_pixel(optics, {300.0f, 1000.0f}));
        check(back && std::fabs(back->x - 300.0f) < 1e-2f && std::fabs(back->y - 1000.0f) < 1e-2f, "pixel -> direction -> pixel round-trips");
        check(!pixel_from_direction(optics, glm::vec3(0, 0, 1)).has_value(), "a direction behind the view has no pixel");
        check(pixels_per_degree(optics) > 40.0f && pixels_per_degree(optics) < 60.0f, "a 27-inch 1440p monitor at 65 cm is about 50 pixels per degree");

        // An asymmetric HMD eye: the edge angles land on the image edges.
        const ViewOptics eye = optics_from_fov(-0.9f, 0.6f, 0.7f, -0.5f, 2000, 2000);
        const auto left_edge = pixel_from_direction(eye, glm::vec3(std::tan(-0.9f), 0.0f, -1.0f));
        check(left_edge && std::fabs(left_edge->x) < 1e-2f, "the left field-of-view edge is pixel column 0");
        const auto up_edge = pixel_from_direction(eye, glm::vec3(0.0f, std::tan(0.7f), -1.0f));
        check(up_edge && std::fabs(up_edge->y) < 1e-2f, "the top field-of-view edge is pixel row 0");

        // Window mapping.
        const DisplayRect window{100.0f, 50.0f, 800.0f, 600.0f};
        const glm::vec2 inside = window_pixel_from_screen_point({0.25f, 0.4f}, display, window);
        check(std::fabs(inside.x - (640.0f - 100.0f)) < 1e-3f && std::fabs(inside.y - (576.0f - 50.0f)) < 1e-3f, "a screen point maps to window-relative pixels");
        check(pixel_in_window(inside, window) && !pixel_in_window({-1.0f, 10.0f}, window) && !pixel_in_window({800.0f, 10.0f}, window), "window containment is half-open");
    }

    // ---- foveation: rings follow the gaze, widen with error, latency and saccades ----
    {
        const ViewOptics optics = optics_from_fov(-0.9f, 0.9f, 0.9f, -0.9f, 1600, 1600);
        FoveationConfig config;
        FoveationInput input;
        input.gaze_valid = true;
        input.gaze_direction = glm::vec3(0, 0, -1);
        input.eye_state = EyeState::Fixation;
        const RateMap centred = build_rate_map(optics, 16, 16, input, config);
        check(centred.tiles_x == 100 && centred.tiles_y == 100 && centred.texels.size() == 10000, "one rate per 16-pixel tile");
        check(centred.texel(50, 50) == RateMap::pack(0, 0), "the tile under the gaze is full rate");
        check(RateMap::log2_width_of(centred.texel(0, 0)) == 2 && RateMap::log2_height_of(centred.texel(0, 0)) == 2, "the far corner is the periphery's 4x4");
        const f32 cost_centred = relative_shading_cost(centred);
        check(cost_centred < 0.5f && cost_centred > 0.02f, "foveation cuts shading cost by more than half");

        // Looking left moves the sharp region left.
        input.gaze_direction = direction_at(-30.0f);
        const RateMap left = build_rate_map(optics, 16, 16, input, config);
        const auto left_pixel = pixel_from_direction(optics, input.gaze_direction);
        check(left_pixel.has_value(), "the left gaze is inside the view");
        if (left_pixel) {
            const u32 tx = static_cast<u32>(left_pixel->x) / 16;
            const u32 ty = static_cast<u32>(left_pixel->y) / 16;
            check(left.texel(tx, ty) == RateMap::pack(0, 0), "the sharp tile follows the gaze to the left");
            check(RateMap::log2_width_of(left.texel(99, 50)) >= 1, "the opposite side is coarse");
        }
        check(left.texel(50, 50) != RateMap::pack(0, 0), "the view's centre is no longer sharp when looking 30 degrees left");

        // A faster eye and a saccade both widen the sharp region (cost goes up).
        input.gaze_direction = glm::vec3(0, 0, -1);
        input.angular_velocity_dps = 300.0f;
        const f32 cost_fast = relative_shading_cost(build_rate_map(optics, 16, 16, input, config));
        check(cost_fast > cost_centred, "a moving eye widens the fine region by the distance it covers during the latency");
        input.angular_velocity_dps = 0.0f;
        input.eye_state = EyeState::Saccade;
        const f32 cost_saccade = relative_shading_cost(build_rate_map(optics, 16, 16, input, config));
        check(cost_saccade > cost_centred, "a saccade widens the fine region");

        // No gaze: a fixed profile centred on the view, symmetric.
        FoveationInput none;
        none.gaze_valid = false;
        const RateMap fixed = build_rate_map(optics, 16, 16, none, config);
        check(fixed.texel(50, 50) == RateMap::pack(0, 0) && fixed.texel(0, 0) == fixed.texel(99, 99) && fixed.texel(0, 99) == fixed.texel(99, 0),
              "without gaze the profile is a fixed one centred on the view");
        FoveationInput blink;
        blink.gaze_valid = true;
        blink.eye_state = EyeState::Blink;
        blink.gaze_direction = direction_at(-30.0f);
        check(build_rate_map(optics, 16, 16, blink, config).texels == fixed.texels, "during a blink the profile falls back to the fixed one, not the last gaze");

        // Hardware limits.
        FoveationConfig coarse2 = config;
        coarse2.max_log2 = 1;
        const RateMap capped = build_rate_map(optics, 16, 16, input, coarse2);
        bool within = true;
        for (const SFT::u8 texel : capped.texels) {
            within = within && RateMap::log2_width_of(texel) <= 1 && RateMap::log2_height_of(texel) <= 1;
        }
        check(within, "max_log2 caps the coarsest fragment");
        FoveationConfig off = config;
        off.max_log2 = 0;
        check(relative_shading_cost(build_rate_map(optics, 16, 16, input, off)) == 1.0f, "max_log2 = 0 disables foveation");

        // A tile size that does not divide the image still covers it.
        const RateMap odd = build_rate_map(optics_from_fov(-0.9f, 0.9f, 0.9f, -0.9f, 1000, 900), 32, 32, input, config);
        check(odd.tiles_x == 32 && odd.tiles_y == 29, "partial tiles at the edges are counted");
    }

    // ---- gaze direction seen from an eye: the converged point, not the head's direction ----
    {
        GazeSample sample = head_sample(0, glm::vec3(0, 0, -1));
        sample.space = Space::Head;
        sample.convergence_distance_m = 0.5f;
        // The right eye sits 32 mm to the right: a point 0.5 m straight ahead of the head is slightly to the eye's left.
        const glm::mat4 right_eye_view = glm::translate(glm::mat4(1.0f), glm::vec3(-0.032f, 0.0f, 0.0f));
        const glm::vec3 from_right = gaze_direction_in_view(sample, right_eye_view);
        check(from_right.x < 0.0f && std::fabs(angle_deg(from_right, glm::vec3(0, 0, -1)) - glm::degrees(std::atan(0.032f / 0.5f))) < 0.05f,
              "the right eye looks slightly left to a near fixation point");
        sample.convergence_distance_m = 0.0f;
        check(angle_deg(gaze_direction_in_view(sample, right_eye_view, 2.0f), glm::vec3(0, 0, -1)) < 1.0f, "a missing distance falls back to the default");
        GazeSample invalid = sample;
        invalid.valid = false;
        check(gaze_direction_in_view(invalid, right_eye_view) == glm::vec3(0, 0, -1), "an invalid sample looks straight ahead");
    }

    // ---- per-display planning: each eye projects the gaze through its own optics ----
    {
        // Eyes 64 mm apart whose fields of view are clipped on the nose side, as in most headsets.
        const ViewOptics left_optics = optics_from_fov(-1.0f, 0.8f, 0.9f, -0.9f, 1600, 1800);
        const ViewOptics right_optics = optics_from_fov(-0.8f, 1.0f, 0.9f, -0.9f, 1600, 1800);
        const std::array<ViewFoveationTarget, 2> targets{
            ViewFoveationTarget{left_optics, glm::translate(glm::mat4(1.0f), glm::vec3(0.032f, 0.0f, 0.0f))},   // the left eye sits at x = -0.032
            ViewFoveationTarget{right_optics, glm::translate(glm::mat4(1.0f), glm::vec3(-0.032f, 0.0f, 0.0f))}}; // the right eye sits at x = +0.032

        GazeSample sample = head_sample(0, direction_at(-20.0f, 5.0f));
        sample.space = Space::Head;
        FoveationConfig config;
        RatePlanOptions options;
        options.tile_width_px = 16;
        options.tile_height_px = 16;
        options.layered_rate_images = true;

        const RatePlan plan = plan_view_rate_maps(targets, sample, EyeState::Fixation, 0.0f, config, options);
        check(plan.maps.size() == 2 && !plan.merged && plan.gaze_directions.size() == 2, "a layered target gets one map per eye");
        check(angle_deg(plan.gaze_directions[0], plan.gaze_directions[1]) < 1e-4f, "with no fixation depth both eyes get the same direction (the runtime gave a direction only)");
        for (u32 eye = 0; eye < 2; ++eye) {
            const ViewOptics &optics = eye == 0 ? left_optics : right_optics;
            const auto pixel = pixel_from_direction(optics, plan.gaze_directions[eye]);
            check(pixel.has_value(), "the gaze lands inside each eye's image");
            if (pixel) {
                const u32 tx = static_cast<u32>(pixel->x) / 16;
                const u32 ty = static_cast<u32>(pixel->y) / 16;
                check(plan.maps[eye].texel(tx, ty) == RateMap::pack(0, 0), "each eye's sharp tile is under where the gaze lands in that eye's own image");
            }
        }
        const auto left_pixel = pixel_from_direction(left_optics, plan.gaze_directions[0]);
        const auto right_pixel = pixel_from_direction(right_optics, plan.gaze_directions[1]);
        check(left_pixel && right_pixel && std::fabs(left_pixel->x - right_pixel->x) > 100.0f, "the clipped fields of view put the same gaze at different columns in the two eyes");
        check(plan.maps[0].texels != plan.maps[1].texels, "so the two maps differ");

        // A known fixation depth adds parallax between the eyes.
        GazeSample near_sample = sample;
        near_sample.convergence_distance_m = 0.4f;
        const RatePlan near_plan = plan_view_rate_maps(targets, near_sample, EyeState::Fixation, 0.0f, config, options);
        check(angle_deg(near_plan.gaze_directions[0], near_plan.gaze_directions[1]) > 3.0f, "a 0.4 m fixation shows several degrees of parallax between the eyes");

        // One shared rate image: the maps are merged, finest wins, and nothing either eye resolves is lost.
        options.layered_rate_images = false;
        const RatePlan shared = plan_view_rate_maps(targets, sample, EyeState::Fixation, 0.0f, config, options);
        check(shared.merged && shared.maps.size() == 1, "without layered rate images one merged map serves both eyes");
        bool union_ok = shared.maps.size() == 1;
        const auto area = [](SFT::u8 texel) { return (1u << RateMap::log2_width_of(texel)) * (1u << RateMap::log2_height_of(texel)); };
        for (usize i = 0; union_ok && i < shared.maps[0].texels.size(); ++i) {
            union_ok = area(shared.maps[0].texels[i]) == std::min(area(plan.maps[0].texels[i]), area(plan.maps[1].texels[i]));
        }
        check(union_ok, "each merged tile is the finer of the two eyes' tiles");
        check(shared.maps.size() == 1 && relative_shading_cost(shared.maps[0]) >= std::max(relative_shading_cost(plan.maps[0]), relative_shading_cost(plan.maps[1])) - 1e-6f,
              "merging costs at least as much as either eye alone");

        // Averaging the two gazes (the naive way) would put the fine region between the eyes' own: the merge keeps both.
        const auto tile_of = [](const ViewOptics &optics, glm::vec3 direction) {
            const auto pixel = pixel_from_direction(optics, direction);
            return std::pair<u32, u32>{static_cast<u32>(pixel->x) / 16, static_cast<u32>(pixel->y) / 16};
        };
        const auto [lx, ly] = tile_of(left_optics, plan.gaze_directions[0]);
        const auto [rx, ry] = tile_of(right_optics, plan.gaze_directions[1]);
        check(shared.maps[0].texel(lx, ly) == RateMap::pack(0, 0) && shared.maps[0].texel(rx, ry) == RateMap::pack(0, 0), "the merged map is sharp at both eyes' own fixation tiles");

        // Differently sized displays cannot share one rate image: they stay separate rather than being mangled.
        const std::array<ViewFoveationTarget, 2> uneven{targets[0], ViewFoveationTarget{optics_from_fov(-0.8f, 1.0f, 0.9f, -0.9f, 1200, 1200), targets[1].space_to_view}};
        const RatePlan uneven_plan = plan_view_rate_maps(uneven, sample, EyeState::Fixation, 0.0f, config, options);
        check(!uneven_plan.merged && uneven_plan.maps.size() == 2, "maps of different sizes are not merged");
        check(merge_finest({}).texels.empty(), "merging nothing gives nothing");

        // No usable gaze, a display tracker's screen-space gaze, or a blink: every eye gets the fixed lens-centred profile.
        GazeSample lost = sample;
        lost.valid = false;
        options.layered_rate_images = true;
        const RatePlan fixed = plan_view_rate_maps(targets, lost, EyeState::Lost, 0.0f, config, options);
        check(fixed.gaze_directions.empty() && fixed.maps.size() == 2 && fixed.maps[0].texel(50, 56) == RateMap::pack(0, 0), "lost gaze falls back to a fixed profile per eye");
        const RatePlan screen_plan = plan_view_rate_maps(targets, screen_sample(0, {0.2f, 0.2f}), EyeState::Fixation, 0.0f, config, options);
        check(screen_plan.gaze_directions.empty(), "a screen-space sample says nothing about a headset display, so the fixed profile is used");
    }

    // ---- to_world ----
    {
        GazeSample sample = head_sample(0, glm::vec3(0, 0, -1));
        sample.space = Space::Tracking;
        sample.combined.origin = glm::vec3(0.0f, 1.6f, 0.0f);
        // The rig is turned 90 degrees about +Y and placed at x = 5: forward (-Z) becomes -X.
        glm::mat4 rig = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f)) * glm::mat4_cast(glm::angleAxis(glm::half_pi<f32>(), glm::vec3(0, 1, 0)));
        const WorldRay world = to_world(sample, rig);
        check(world.ok && angle_deg(world.ray.direction, glm::vec3(-1, 0, 0)) < 1e-4f && std::fabs(world.ray.origin.x - 5.0f) < 1e-4f, "a tracking-space ray is placed in the world by the rig");
        check(!to_world(screen_sample(0, {0.5f, 0.5f}), rig).ok, "a screen-space sample has no world ray");
        GazeSample invalid = sample;
        invalid.valid = false;
        check(!to_world(invalid, rig).ok, "an invalid sample has no world ray");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GazeTest: ok\n";
    return 0;
}
