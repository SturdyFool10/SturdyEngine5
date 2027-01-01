// Rust <-> SturdyEngine 5 shim for the gaze service and foveation. See src/gaze.rs.
#pragma once

#include <array>
#include <cstdint>

#include <rust/cxx.h>

namespace sturdy_rs::gaze {

    struct GazeSampleDesc;
    struct GazeStateDesc;
    struct GazeCapabilitiesDesc;
    struct GazeProviderInfoDesc;
    struct GazeServiceConfigDesc;
    struct GazeWorldRay;
    struct FoveationConfigDesc;
    struct RateMapDesc;
    struct FoveationTargetDesc;
    struct RatePlanDesc;

    GazeStateDesc gaze_get_state();
    void gaze_submit(const GazeSampleDesc &sample);
    bool gaze_enable_tobii(rust::Str library_path, std::uint32_t display_id, std::int32_t field_of_use, rust::String &why);
    rust::Vec<GazeProviderInfoDesc> gaze_providers();
    GazeServiceConfigDesc gaze_service_config();
    std::int64_t gaze_now_ns();

    std::uint32_t gaze_add_push_provider(rust::Str name, std::uint32_t kind, std::int32_t priority, const GazeCapabilitiesDesc &capabilities);
    bool gaze_push_submit(std::uint32_t provider, const GazeSampleDesc &sample);
    void gaze_remove_provider(std::uint32_t provider);

    GazeWorldRay gaze_to_world(const GazeSampleDesc &sample, std::array<float, 16> space_to_world);
    std::array<float, 3> gaze_direction_in_view(const GazeSampleDesc &sample, std::array<float, 16> space_to_view, float fallback_distance_m);

    FoveationConfigDesc foveation_default_config();
    RateMapDesc foveation_build_rate_map(float tan_left, float tan_right, float tan_up, float tan_down, std::uint32_t width_px, std::uint32_t height_px,
                                         std::uint32_t tile_width_px, std::uint32_t tile_height_px, rust::Slice<const float> gaze_direction,
                                         std::uint32_t eye_state, float angular_velocity_dps, const FoveationConfigDesc &config);
    RatePlanDesc foveation_plan_views(rust::Slice<const FoveationTargetDesc> targets, const GazeSampleDesc &sample, std::uint32_t eye_state,
                                      float angular_velocity_dps, const FoveationConfigDesc &config, std::uint32_t tile_width_px,
                                      std::uint32_t tile_height_px, bool layered_rate_images, float fallback_distance_m);
    RateMapDesc foveation_merge_finest(rust::Slice<const RateMapDesc> maps);
    float foveation_relative_cost(const RateMapDesc &map);

} // namespace sturdy_rs::gaze
