// Rust <-> SturdyEngine 5 shim for the OpenXR session objects of the engine's VR runtime. See src/vr_session.rs.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <rust/cxx.h>

#include "sturdy_rs/shim.hpp"

namespace sturdy_rs::vr_session {

    using EngineView = ::sturdy_rs::EngineView;

    struct ActionSetDesc;
    struct ActionDesc;
    struct ProfileDesc;
    struct BooleanStateDesc;
    struct FloatStateDesc;
    struct Vector2StateDesc;
    struct ParametricDesc;
    struct ParametricPropsDesc;
    struct SystemInfoDesc;
    struct ViewConfigViewDesc;
    struct VrUpdateDesc;
    struct SpaceLocationDesc;
    struct LocatedViewsDesc;
    struct SwapchainDescBr;
    struct LayerDesc;
    struct MaskDesc;
    struct RenderModelInfoDesc;
    struct RenderModelAssetDesc;
    struct NodeStateDesc;

    /// An engine with no window and no GPU.
    struct DetachedEngine {
        EngineView engine;
    };
    std::unique_ptr<DetachedEngine> detached_engine_new();
    EngineView &detached_engine_view(DetachedEngine &engine);

    void vr_set_actions(EngineView &engine, const rust::Vec<ActionSetDesc> &sets, const rust::Vec<ActionDesc> &actions, const rust::Vec<ProfileDesc> &profiles);
    bool vr_action_ready(EngineView &engine, std::uint32_t action);
    rust::String vr_action_report(EngineView &engine);
    void vr_sync_actions(EngineView &engine, rust::Slice<const std::uint32_t> sets);
    BooleanStateDesc vr_get_boolean(EngineView &engine, std::uint32_t action, rust::Str subaction);
    FloatStateDesc vr_get_float(EngineView &engine, std::uint32_t action, rust::Str subaction);
    Vector2StateDesc vr_get_vector2(EngineView &engine, std::uint32_t action, rust::Str subaction);
    bool vr_pose_active(EngineView &engine, std::uint32_t action, rust::Str subaction);
    void vr_vibrate(EngineView &engine, std::uint32_t action, rust::Str subaction, std::int64_t duration_ns, float frequency_hz, float amplitude);
    void vr_stop_vibration(EngineView &engine, std::uint32_t action, rust::Str subaction);
    rust::String vr_current_profile(EngineView &engine, rust::Str user_path);
    void vr_vibrate_parametric(EngineView &engine, std::uint32_t action, rust::Str subaction, const ParametricDesc &effect);
    ParametricPropsDesc vr_parametric_properties(EngineView &engine, std::uint32_t action, rust::Str subaction);

    SystemInfoDesc vr_system_info(EngineView &engine);
    rust::Vec<ViewConfigViewDesc> vr_view_config_views(EngineView &engine);
    rust::Vec<std::uint32_t> vr_blend_modes(EngineView &engine);
    VrUpdateDesc vr_last_update(EngineView &engine);
    std::uint32_t vr_session_generation(EngineView &engine);
    void vr_request_exit(EngineView &engine);

    std::uint32_t vr_space_create_reference(EngineView &engine, std::uint32_t space_type, std::array<float, 7> offset);
    std::uint32_t vr_space_create_action(EngineView &engine, std::uint32_t action, rust::Str subaction, std::array<float, 7> offset);
    void vr_space_destroy(EngineView &engine, std::uint32_t id);
    SpaceLocationDesc vr_space_locate(EngineView &engine, std::uint32_t space, std::uint32_t base, std::int64_t time_ns, bool eye_gaze_sample_time);
    rust::Vec<SpaceLocationDesc> vr_spaces_locate(EngineView &engine, rust::Slice<const std::uint32_t> spaces, std::uint32_t base, std::int64_t time_ns);
    LocatedViewsDesc vr_locate_views(EngineView &engine, std::uint32_t space, std::int64_t time_ns);

    rust::Vec<std::int64_t> vr_swapchain_formats(EngineView &engine);
    std::uint32_t vr_swapchain_create(EngineView &engine, const SwapchainDescBr &desc);
    void vr_swapchain_destroy(EngineView &engine, std::uint32_t id);
    rust::Vec<std::uint64_t> vr_swapchain_images(EngineView &engine, std::uint32_t id);
    std::uint32_t vr_swapchain_acquire(EngineView &engine, std::uint32_t id);
    void vr_swapchain_wait(EngineView &engine, std::uint32_t id, std::int64_t timeout_ns);
    void vr_swapchain_release(EngineView &engine, std::uint32_t id);
    void vr_end_frame_layers(EngineView &engine, float near_z, float far_z, bool reverse_z, rust::Slice<const LayerDesc> layers);

    MaskDesc vr_visibility_mask(EngineView &engine, std::uint32_t view, std::uint32_t mask_type);
    rust::Vec<std::uint64_t> vr_render_model_ids(EngineView &engine);
    std::uint32_t vr_render_model_create(EngineView &engine, std::uint64_t runtime_id, const rust::Vec<rust::String> &gltf_extensions);
    void vr_render_model_destroy(EngineView &engine, std::uint32_t model);
    RenderModelInfoDesc vr_render_model_info(EngineView &engine, std::uint32_t model);
    RenderModelAssetDesc vr_render_model_asset(EngineView &engine, std::array<std::uint8_t, 16> cache_id);
    rust::Vec<NodeStateDesc> vr_render_model_node_states(EngineView &engine, std::uint32_t model, std::int64_t time_ns);
    rust::Vec<rust::String> vr_render_model_user_paths(EngineView &engine, std::uint32_t model);
    std::uint32_t vr_render_model_space(EngineView &engine, std::uint32_t model);

} // namespace sturdy_rs::vr_session
