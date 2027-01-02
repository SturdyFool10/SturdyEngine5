/// The gaze optics through the C ABI: building view optics from a display or a field of view, pixel <-> direction round trips, angles, and window mapping.
/// Pure math; no engine or GPU.

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <string>

#include <FFI/Sturdy.h>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            SFT::Foundation::log_error("GazeOpticsFfiTest: {}", description);
            ++failures;
        }
    }

    bool near(float a, float b, float tolerance = 1e-3f) { return std::fabs(a - b) <= tolerance; }

} // namespace

int main() {
    SturdyGazeViewOptics optics{};
    // A symmetric 90 degree field of view, with OpenXR's signed angles (left and down are negative): the tangents are +-1, and the centre pixel
    // looks straight ahead.
    check(sturdy_gaze_optics_from_fov(-0.785398f, 0.785398f, 0.785398f, -0.785398f, 1000, 1000, &optics) == STURDY_OK, "optics_from_fov");
    check(near(std::fabs(optics.tan_left), 1.0f, 1e-2f) && near(optics.tan_right, 1.0f, 1e-2f), "tangents of a 90 degree field");

    const float centre[2] = {500.0f, 500.0f};
    float direction[3] = {};
    check(sturdy_gaze_direction_from_pixel(&optics, centre, direction) == STURDY_OK, "direction_from_pixel");
    check(near(direction[0], 0.0f, 1e-2f) && near(direction[1], 0.0f, 1e-2f) && direction[2] < 0.0f, "the centre looks down -z");

    // A pixel survives the round trip through a direction.
    const float pixel[2] = {250.0f, 700.0f};
    float back_direction[3] = {};
    float back_pixel[2] = {};
    SturdyBool visible = STURDY_FALSE;
    check(sturdy_gaze_direction_from_pixel(&optics, pixel, back_direction) == STURDY_OK, "direction_from_pixel off-centre");
    check(sturdy_gaze_pixel_from_direction(&optics, back_direction, back_pixel, &visible) == STURDY_OK && visible != STURDY_FALSE, "pixel_from_direction");
    check(near(back_pixel[0], pixel[0], 0.5f) && near(back_pixel[1], pixel[1], 0.5f), "pixel round trip");

    // Behind the view is not visible.
    const float behind[3] = {0.0f, 0.0f, 1.0f};
    check(sturdy_gaze_pixel_from_direction(&optics, behind, back_pixel, &visible) == STURDY_OK && visible == STURDY_FALSE, "behind the view is not visible");

    const float x_axis[3] = {1.0f, 0.0f, 0.0f};
    const float y_axis[3] = {0.0f, 1.0f, 0.0f};
    float degrees = 0.0f;
    check(sturdy_gaze_angle_between_deg(x_axis, y_axis, &degrees) == STURDY_OK && near(degrees, 90.0f, 0.01f), "angle between perpendicular axes");

    float pixels_per_degree = 0.0f;
    check(sturdy_gaze_pixels_per_degree(&optics, &pixels_per_degree) == STURDY_OK && pixels_per_degree > 0.0f, "pixels_per_degree");

    // A display: its optics are built from its size and the viewing distance.
    SturdyGazeDisplayGeometry display{};
    check(sturdy_gaze_display_geometry_init(&display) == STURDY_OK && display.width_px == 2560, "display_geometry_init");
    SturdyGazeViewOptics display_optics{};
    check(sturdy_gaze_optics_from_display(&display, &display_optics) == STURDY_OK && display_optics.width_px == display.width_px, "optics_from_display");

    // The middle of the display is the middle of a window that fills it, and a window at an offset shifts the pixel.
    const SturdyGazeDisplayRect full{0.0f, 0.0f, 2560.0f, 1440.0f};
    const float middle[2] = {0.5f, 0.5f};
    float window_pixel[2] = {};
    check(sturdy_gaze_window_pixel_from_screen_point(middle, &display, &full, window_pixel) == STURDY_OK, "window_pixel_from_screen_point");
    check(near(window_pixel[0], 1280.0f, 1.0f) && near(window_pixel[1], 720.0f, 1.0f), "the display middle is the window middle");
    SturdyBool inside = STURDY_FALSE;
    check(sturdy_gaze_pixel_in_window(window_pixel, &full, &inside) == STURDY_OK && inside != STURDY_FALSE, "pixel_in_window");
    const float outside_pixel[2] = {-5.0f, 10.0f};
    check(sturdy_gaze_pixel_in_window(outside_pixel, &full, &inside) == STURDY_OK && inside == STURDY_FALSE, "a pixel left of the window is outside");

    // Bad input is refused.
    const float not_finite[2] = {NAN, 0.0f};
    check(sturdy_gaze_direction_from_pixel(&optics, not_finite, direction) == STURDY_ERROR_INVALID_ARGUMENT, "NaN pixel rejected");
    check(sturdy_gaze_direction_from_pixel(nullptr, centre, direction) == STURDY_ERROR_INVALID_ARGUMENT, "null optics rejected");
    check(sturdy_gaze_optics_from_fov(NAN, 1.0f, 1.0f, -1.0f, 10, 10, &optics) == STURDY_ERROR_INVALID_ARGUMENT, "NaN angle rejected");

    // The VR settings default to off and round-trip through the struct sizes the ABI checks.
    SturdyVrSettings vr{};
    check(sturdy_vr_settings_init(&vr) == STURDY_OK && vr.struct_size == sizeof(SturdyVrSettings) && vr.enabled == STURDY_FALSE, "vr_settings_init: VR off");
    check(vr.render_scale == 1.0f && vr.cpu_level == -1 && vr.gpu_level == -1, "vr defaults");
    check(vr.features == nullptr && vr.feature_count == 0, "vr settings start with a NULL feature list (keep what is set)");

    // A provider the host registers itself: listed with its name and priority, accepts samples, and is gone after removal.
    uint32_t before = 0;
    check(sturdy_gaze_provider_count(&before) == STURDY_OK, "provider_count");
    SturdyGazeCapabilities caps{};
    check(sturdy_gaze_capabilities_init(&caps) == STURDY_OK && caps.struct_size == sizeof(SturdyGazeCapabilities), "capabilities_init");
    caps.per_eye = STURDY_TRUE;
    uint32_t provider = 0;
    check(sturdy_gaze_provider_add("Test tracker", STURDY_GAZE_SOURCE_EXTERNAL, 7, &caps, &provider) == STURDY_OK && provider != 0, "provider_add");
    uint32_t after = 0;
    check(sturdy_gaze_provider_count(&after) == STURDY_OK && after == before + 1, "the provider is counted");
    bool listed = false;
    for (uint32_t i = 0; i < after; ++i) {
        SturdyGazeProviderInfo info{};
        info.struct_size = sizeof(info);
        char name[64] = {};
        uint64_t name_length = 0;
        check(sturdy_gaze_provider_info(i, &info, name, sizeof(name), &name_length) == STURDY_OK, "provider_info");
        if (info.id == provider) {
            listed = true;
            check(std::string(name) == "Test tracker" && name_length == 13, "provider name (the length counts the terminator)");
            check(info.priority == 7, "provider priority");
            check(info.capabilities.per_eye != STURDY_FALSE, "provider capabilities");
        }
    }
    check(listed, "the provider is listed");
    SturdyGazeSample sample{};
    check(sturdy_gaze_sample_init(&sample) == STURDY_OK, "sample_init");
    check(sturdy_gaze_provider_submit(provider, &sample) == STURDY_OK, "provider_submit");
    check(sturdy_gaze_provider_submit(provider + 1000, &sample) == STURDY_ERROR_INVALID_HANDLE, "an unknown provider id is refused");
    check(sturdy_gaze_provider_remove(provider) == STURDY_OK, "provider_remove");
    uint32_t removed = 0;
    check(sturdy_gaze_provider_count(&removed) == STURDY_OK && removed == before, "the provider is gone");
    check(sturdy_gaze_provider_submit(provider, &sample) == STURDY_ERROR_INVALID_HANDLE, "submitting to a removed provider is refused");

    SturdyGazeServiceConfig service{};
    service.struct_size = sizeof(service);
    check(sturdy_gaze_service_config(&service) == STURDY_OK && service.stale_after_ns > 0 && service.smooth != STURDY_FALSE, "service_config defaults");
    int64_t now = 0;
    check(sturdy_gaze_now_ns(&now) == STURDY_OK && now > 0, "now_ns");

    // Rate maps: the merged map takes the finer (smaller) rate of each tile, and a full-rate map costs 1.
    const uint8_t maps[8] = {0x0A, 0x00, 0x05, 0x0F, 0x00, 0x0A, 0x0F, 0x05}; // two maps of 2x2: packed (log2_width << 2) | log2_height
    uint8_t merged[4] = {};
    check(sturdy_foveation_merge_finest(maps, 2, 2, 2, merged, sizeof(merged)) == STURDY_OK, "merge_finest");
    check(merged[0] == 0x00 && merged[1] == 0x00 && merged[2] == 0x05 && merged[3] == 0x05, "the finest rate wins per tile");
    check(sturdy_foveation_merge_finest(maps, 2, 2, 2, merged, 3) == STURDY_ERROR_BUFFER_TOO_SMALL, "merge_finest reports a short buffer");
    const uint8_t full_rate[4] = {0, 0, 0, 0};
    float cost = 0.0f;
    check(sturdy_foveation_relative_cost(full_rate, 2, 2, &cost) == STURDY_OK && near(cost, 1.0f), "a full-rate map costs 1");
    const uint8_t quarter[4] = {0x05, 0x05, 0x05, 0x05}; // 2x2 pixel fragments: a quarter of the work
    check(sturdy_foveation_relative_cost(quarter, 2, 2, &cost) == STURDY_OK && near(cost, 0.25f), "a 2x2 map costs a quarter");

    if (failures != 0) {
        SFT::Foundation::log_error("GazeOpticsFfiTest: {} check(s) failed", failures);
        return 1;
    }
    SFT::Foundation::log_info("GazeOpticsFfiTest passed");
    return 0;
}
