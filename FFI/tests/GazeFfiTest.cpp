/// The gaze C ABI: a host's tracker feeds the engine's gaze service, the state comes back smoothed and classified, rays convert to world and to a view,
/// foveation maps build from a gaze, and bad arguments are rejected with a reason.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include <Gaze/Gaze.hpp>
#include <FFI/Sturdy.h>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "GazeFfiTest: %s\n", description);
            ++failures;
        }
    }

    constexpr int64_t ms = 1'000'000;

    SturdyGazeSample head_sample(int64_t time_ns, float yaw_degrees) {
        SturdyGazeSample sample;
        (void)sturdy_gaze_sample_init(&sample);
        sample.space = STURDY_GAZE_SPACE_TRACKING;
        sample.timestamp_ns = time_ns;
        sample.valid = STURDY_TRUE;
        sample.combined.valid = STURDY_TRUE;
        const float yaw = yaw_degrees * 3.14159265f / 180.0f;
        sample.combined.direction[0] = std::sin(yaw);
        sample.combined.direction[1] = 0.0f;
        sample.combined.direction[2] = -std::cos(yaw);
        sample.combined.origin[1] = 1.6f;
        return sample;
    }

    SturdyGazeState state() {
        SturdyGazeState out;
        std::memset(&out, 0, sizeof(out));
        out.struct_size = sizeof(out);
        check(sturdy_gaze_get_state(&out) == STURDY_OK, "the gaze state is readable");
        return out;
    }

} // namespace

int main() {
    // ---- defaults ----
    SturdyGazeSample neutral;
    check(sturdy_gaze_sample_init(&neutral) == STURDY_OK && neutral.struct_size == sizeof(SturdyGazeSample), "a sample initialises with its size");
    check(neutral.combined.direction[2] == -1.0f && neutral.confidence == 1.0f && neutral.combined.openness == 1.0f && neutral.valid == STURDY_FALSE,
          "init looks straight ahead with full confidence and nothing valid");
    check(sturdy_gaze_sample_init(nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null sample is rejected");
    check(!state().available, "with no tracker the gaze is unavailable");

    // ---- a host's tracker feeds the service ----
    int64_t now = SFT::Gaze::Service::now_ns();
    for (int i = 0; i < 30; ++i) {
        SturdyGazeSample sample = head_sample(now, 10.0f);
        check(sturdy_gaze_submit(&sample) == STURDY_OK, "a sample is accepted");
        SFT::Gaze::global_service().update(now);
        now += 8 * ms;
    }
    SturdyGazeState current = state();
    check(current.available && current.sample.valid && current.sample.source == STURDY_GAZE_SOURCE_EXTERNAL, "a submitted gaze is available and marked external");
    check(current.eye_state == STURDY_EYE_STATE_FIXATION && current.fixation_duration_s > 0.1f, "a steady gaze is a fixation");
    check(std::fabs(current.sample.combined.direction[0] - std::sin(10.0f * 3.14159265f / 180.0f)) < 1e-3f, "the direction comes back");
    check(current.sequence == 30, "every sample was counted");

    // ---- Tobii: absent here, which is an ordinary answer ----
    SturdyBool tobii_enabled = STURDY_TRUE;
    check(sturdy_gaze_enable_tobii("/nonexistent/libtobii_stream_engine.so", 0, 1, &tobii_enabled) == STURDY_OK && tobii_enabled == STURDY_FALSE,
          "a missing Tobii library is reported as not enabled, not as an error");
    check(sturdy_gaze_enable_tobii(nullptr, 0, 3, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown field of use is rejected");

    // ---- validation ----
    SturdyGazeSample bad = head_sample(now, 0.0f);
    bad.combined.direction[0] = std::nanf("");
    check(sturdy_gaze_submit(&bad) == STURDY_ERROR_INVALID_ARGUMENT, "a NaN direction is rejected before it can poison the filter");
    SturdyGazeSample small = head_sample(now, 0.0f);
    small.struct_size = 8;
    check(sturdy_gaze_submit(&small) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a too-small struct_size is rejected");
    check(sturdy_gaze_submit(nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null sample is rejected");
    SturdyGazeState tiny;
    std::memset(&tiny, 0, sizeof(tiny));
    tiny.struct_size = 4;
    check(sturdy_gaze_get_state(&tiny) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a too-small state struct is rejected");

    // ---- to world: the rig is turned 90 degrees about +Y and placed at x = 5 ----
    SturdyGazeSample ahead = head_sample(now, 0.0f);
    const float rig[16] = {0, 0, -1, 0, /**/ 0, 1, 0, 0, /**/ 1, 0, 0, 0, /**/ 5, 0, 0, 1};
    float origin[3];
    float direction[3];
    SturdyBool ok = STURDY_FALSE;
    check(sturdy_gaze_to_world(&ahead, rig, origin, direction, &ok) == STURDY_OK && ok == STURDY_TRUE, "a tracking-space sample converts to world");
    check(std::fabs(direction[0] + 1.0f) < 1e-5f && std::fabs(origin[0] - 5.0f) < 1e-5f && std::fabs(origin[1] - 1.6f) < 1e-5f, "forward becomes -X and the origin is placed by the rig");
    SturdyGazeSample screen = head_sample(now, 0.0f);
    screen.space = STURDY_GAZE_SPACE_SCREEN;
    check(sturdy_gaze_to_world(&screen, rig, origin, direction, &ok) == STURDY_OK && ok == STURDY_FALSE, "a screen-space sample has no world ray");

    // ---- direction in a view: an eye 32 mm to the right looks slightly left at a point 0.5 m ahead ----
    SturdyGazeSample near_point = head_sample(now, 0.0f);
    near_point.combined.origin[1] = 0.0f;
    near_point.convergence_distance_m = 0.5f;
    const float right_eye_view[16] = {1, 0, 0, 0, /**/ 0, 1, 0, 0, /**/ 0, 0, 1, 0, /**/ -0.032f, 0, 0, 1};
    float in_view[3];
    check(sturdy_gaze_direction_in_view(&near_point, right_eye_view, 2.0f, in_view) == STURDY_OK && in_view[0] < 0.0f && in_view[2] < 0.0f, "the right eye looks slightly left");
    check(std::fabs(in_view[0] / -in_view[2] + 0.032f / 0.5f) < 1e-3f, "by atan(0.032 / 0.5)");

    // ---- foveation ----
    SturdyViewOptics optics;
    check(sturdy_view_optics_from_fov(-0.9f, 0.9f, 0.9f, -0.9f, 1600, 1600, &optics) == STURDY_OK && optics.width_px == 1600, "optics build from a field of view");
    check(sturdy_view_optics_from_fov(0.9f, -0.9f, 0.9f, -0.9f, 1600, 1600, &optics) == STURDY_ERROR_INVALID_ARGUMENT, "an inverted field of view is rejected");
    SturdyViewOptics display;
    check(sturdy_view_optics_from_display(600.0f, 340.0f, 650.0f, 2560, 1440, &display) == STURDY_OK && display.tan_right > 0.4f, "optics build from a display");
    SturdyFoveationConfig config;
    check(sturdy_foveation_config_init(&config) == STURDY_OK && config.struct_size == sizeof(config) && config.rings[0].radius_deg > 0.0f && config.max_log2 == 2, "the config has the engine's defaults");

    const float centre[3] = {0.0f, 0.0f, -1.0f};
    uint32_t tiles_x = 0;
    uint32_t tiles_y = 0;
    float cost = 0.0f;
    check(sturdy_foveation_build_rate_map(&optics, 16, 16, centre, STURDY_EYE_STATE_FIXATION, 0.0f, &config, nullptr, 0, &tiles_x, &tiles_y, &cost) == STURDY_OK && tiles_x == 100 &&
              tiles_y == 100,
          "a null output only reports the size");
    std::vector<uint8_t> texels(tiles_x * tiles_y);
    check(sturdy_foveation_build_rate_map(&optics, 16, 16, centre, STURDY_EYE_STATE_FIXATION, 0.0f, &config, texels.data(), texels.size(), &tiles_x, &tiles_y, &cost) == STURDY_OK,
          "the map is built");
    check(texels[50 * 100 + 50] == 0 && ((texels[0] >> 2) & 3) == 2, "full rate under the gaze, 4x4 in the far corner");
    check(cost > 0.02f && cost < 0.5f, "the relative cost is well below 1");
    check(sturdy_foveation_build_rate_map(&optics, 16, 16, centre, STURDY_EYE_STATE_FIXATION, 0.0f, &config, texels.data(), 10, &tiles_x, &tiles_y, &cost) == STURDY_ERROR_BUFFER_TOO_SMALL &&
              tiles_x == 100,
          "a too-small buffer is reported and the size is still returned");
    float fixed_cost = 0.0f;
    check(sturdy_foveation_build_rate_map(&optics, 16, 16, nullptr, STURDY_EYE_STATE_LOST, 0.0f, &config, nullptr, 0, nullptr, nullptr, &fixed_cost) == STURDY_OK && fixed_cost > cost,
          "with no gaze a wider fixed profile is used");
    check(sturdy_foveation_build_rate_map(&optics, 0, 16, centre, STURDY_EYE_STATE_FIXATION, 0.0f, &config, nullptr, 0, nullptr, nullptr, nullptr) == STURDY_ERROR_INVALID_ARGUMENT,
          "a zero tile size is rejected");
    const float nan_direction[3] = {std::nanf(""), 0.0f, -1.0f};
    check(sturdy_foveation_build_rate_map(&optics, 16, 16, nan_direction, STURDY_EYE_STATE_FIXATION, 0.0f, &config, nullptr, 0, nullptr, nullptr, nullptr) ==
              STURDY_ERROR_INVALID_ARGUMENT,
          "a NaN gaze direction is rejected");

    // ---- planning for both eyes of a headset ----
    SturdyFoveationTarget eyes[2];
    std::memset(eyes, 0, sizeof(eyes));
    for (int i = 0; i < 2; ++i) {
        eyes[i].struct_size = sizeof(SturdyFoveationTarget);
        (void)sturdy_view_optics_from_fov(i == 0 ? -1.0f : -0.8f, i == 0 ? 0.8f : 1.0f, 0.9f, -0.9f, 800, 800, &eyes[i].optics);
        for (int c = 0; c < 4; ++c) eyes[i].space_to_view[c * 5] = 1.0f; // identity
        eyes[i].space_to_view[12] = i == 0 ? 0.032f : -0.032f;           // the eyes sit at -/+ 32 mm
    }
    SturdyGazeSample looking = head_sample(now, -20.0f);
    looking.space = STURDY_GAZE_SPACE_HEAD;
    uint32_t map_count = 0;
    uint64_t total = 0;
    check(sturdy_foveation_plan_views(eyes, 2, &looking, STURDY_EYE_STATE_FIXATION, 0.0f, &config, 16, 16, STURDY_TRUE, 0.0f, nullptr, 0, &map_count, &total) == STURDY_OK &&
              map_count == 2 && total == 2u * 50u * 50u,
          "a layered target gets one map per eye");
    std::vector<uint8_t> plan(total);
    check(sturdy_foveation_plan_views(eyes, 2, &looking, STURDY_EYE_STATE_FIXATION, 0.0f, &config, 16, 16, STURDY_TRUE, 0.0f, plan.data(), plan.size(), &map_count, &total) == STURDY_OK,
          "the maps are built");
    check(std::memcmp(plan.data(), plan.data() + 2500, 2500) != 0, "the two eyes' maps differ, each centred in its own image");
    check(sturdy_foveation_plan_views(eyes, 2, &looking, STURDY_EYE_STATE_FIXATION, 0.0f, &config, 16, 16, STURDY_FALSE, 0.0f, nullptr, 0, &map_count, &total) == STURDY_OK &&
              map_count == 1 && total == 2500,
          "a single rate image gets one merged map");
    check(sturdy_foveation_plan_views(eyes, 2, &looking, STURDY_EYE_STATE_FIXATION, 0.0f, &config, 16, 16, STURDY_TRUE, 0.0f, plan.data(), 10, &map_count, &total) ==
              STURDY_ERROR_BUFFER_TOO_SMALL,
          "a too-small buffer is reported");
    check(sturdy_foveation_plan_views(eyes, 0, &looking, STURDY_EYE_STATE_FIXATION, 0.0f, &config, 16, 16, STURDY_TRUE, 0.0f, nullptr, 0, nullptr, nullptr) ==
              STURDY_ERROR_INVALID_ARGUMENT,
          "no targets is rejected");

    if (failures != 0) {
        (void)std::fprintf(stderr, "GazeFfiTest: %d failure(s)\n", failures);
        return 1;
    }
    (void)std::printf("GazeFfiTest: ok\n");
    return 0;
}
