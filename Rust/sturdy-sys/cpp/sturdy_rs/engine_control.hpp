// Rust <-> SturdyEngine 5 shim for engine calls that sit beside the larger subsystems. See src/engine_control.rs.
#pragma once

#include <array>
#include <cstdint>

#include <rust/cxx.h>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::engine_control {

    using EngineView = ::sturdy_rs::EngineView;

    struct UpdateHookHandle;
    struct DeviceObserverHandle;
    struct PresentTiming;
    struct RuntimeSettings;
    struct RuntimeSettingsOutcome;
    struct PropagationStats;
    struct VrSettingsDesc;
    struct VrApplyOutcome;
    struct VrInfo;
    struct VrFrameDesc;
    struct ViewOptics;
    struct DisplayGeometry;
    struct DisplayRect;
    struct PixelResult;
    struct TextureResult;

    std::uint64_t engine_add_update_hook(EngineView &engine, rust::Box<UpdateHookHandle> hook);
    bool engine_remove_update_hook(EngineView &engine, std::uint64_t id);
    std::uint64_t engine_add_device_observer(EngineView &engine, rust::Box<DeviceObserverHandle> observer);
    void engine_remove_device_observer(EngineView &engine, std::uint64_t token);

    PresentTiming engine_present_timing(const EngineView &engine, std::uint64_t window_id);
    RuntimeSettingsOutcome engine_apply_runtime_settings(EngineView &engine, std::uint64_t window_id, const RuntimeSettings &settings);
    void engine_reset_camera_history(EngineView &engine, std::uint64_t window_id);
    PropagationStats engine_propagate_transforms(EngineView &engine);

    VrInfo vr_info(EngineView &engine);
    VrSettingsDesc vr_settings(EngineView &engine);
    VrApplyOutcome vr_set_settings(EngineView &engine, const VrSettingsDesc &settings);
    VrFrameDesc vr_begin_frame(EngineView &engine);
    rust::String vr_end_frame(EngineView &engine, float near_z, float far_z, bool reverse_z);

    ViewOptics gaze_optics_from_display(const DisplayGeometry &display);
    ViewOptics gaze_optics_from_fov(float angle_left, float angle_right, float angle_up, float angle_down, std::uint32_t width_px,
                                    std::uint32_t height_px);
    std::array<float, 3> gaze_direction_from_pixel(const ViewOptics &optics, std::array<float, 2> pixel);
    PixelResult gaze_pixel_from_direction(const ViewOptics &optics, std::array<float, 3> direction);
    float gaze_angle_between_deg(std::array<float, 3> a, std::array<float, 3> b);
    float gaze_pixels_per_degree(const ViewOptics &optics);
    std::array<float, 2> gaze_window_pixel_from_screen_point(std::array<float, 2> screen_point, const DisplayGeometry &display, const DisplayRect &window);
    bool gaze_pixel_in_window(std::array<float, 2> pixel, const DisplayRect &window);

    TextureResult ui_image_cache_resolve(EngineView &engine, rust::Str path, bool srgb);
    void ui_image_cache_clear(EngineView &engine);

} // namespace sturdy_rs::engine_control
