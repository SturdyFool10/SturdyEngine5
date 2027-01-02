//! Raw `cxx` bindings for the OpenXR session objects of the engine's VR runtime (`Engine::vr()`): input actions and haptics, spaces, swapchains, layers,
//! visibility masks, render models and what the runtime and headset are. Safe wrappers live in `sturdy::vr_session`.
//!
//! A failure (a mistake, a missing session, the runtime refusing) is an exception on the C++ side and an `Err` here. Poses are 7 floats: position, then a
//! quaternion x y z w.

#[cxx::bridge(namespace = "sturdy_rs::vr_session")]
pub mod ffi {
    #[derive(Debug, Clone, Default)]
    struct ActionSetDesc {
        name: String,
        localized_name: String,
        priority: u32,
    }

    #[derive(Debug, Clone, Default)]
    struct ActionDesc {
        set: u32,
        /// 0 boolean, 1 float, 2 vector2, 3 pose, 4 haptic.
        kind: u8,
        name: String,
        localized_name: String,
        subaction_paths: Vec<String>,
    }

    #[derive(Debug, Clone, Default)]
    struct BindingDesc {
        action: u32,
        path: String,
    }

    #[derive(Debug, Clone, Default)]
    struct DpadDesc {
        binding_path: String,
        set: u32,
        force_threshold: f32,
        force_threshold_released: f32,
        center_region: f32,
        wedge_angle: f32,
        sticky: bool,
    }

    #[derive(Debug, Clone, Default)]
    struct ProfileDesc {
        path: String,
        required_extension: String,
        bindings: Vec<BindingDesc>,
        dpads: Vec<DpadDesc>,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct BooleanStateDesc {
        active: bool,
        value: bool,
        changed: bool,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct FloatStateDesc {
        value: f32,
        active: bool,
        changed: bool,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct Vector2StateDesc {
        value: [f32; 2],
        active: bool,
        changed: bool,
    }

    /// A parametric haptic effect as parallel arrays.
    #[derive(Debug, Clone, Default)]
    struct ParametricDesc {
        amplitude_times: Vec<i64>,
        amplitude_values: Vec<f32>,
        frequency_times: Vec<i64>,
        frequency_values: Vec<f32>,
        transient_times: Vec<i64>,
        transient_amplitudes: Vec<f32>,
        transient_frequencies: Vec<f32>,
        min_frequency_hz: f32,
        max_frequency_hz: f32,
        /// 0 none, 1 first, 2 intermediate, 3 last.
        stream_frame: u32,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct ParametricPropsDesc {
        ideal_rate_ns: i64,
        minimum_first_frame_ns: i64,
        min_frequency_hz: f32,
        max_frequency_hz: f32,
    }

    #[derive(Debug, Clone, Default)]
    struct SystemInfoDesc {
        name: String,
        runtime_name: String,
        runtime_version: u64,
        enabled_extensions: Vec<String>,
        vendor_id: u32,
        max_swapchain_width: u32,
        max_swapchain_height: u32,
        max_layers: u32,
        session_state: u32,
        orientation_tracking: bool,
        position_tracking: bool,
        eye_gaze_interaction: bool,
        user_presence: bool,
        foveation_eye_tracked: bool,
        hand_tracking: bool,
        haptic_parametric: bool,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct ViewConfigViewDesc {
        recommended_width: u32,
        recommended_height: u32,
        recommended_samples: u32,
        max_width: u32,
        max_height: u32,
        max_samples: u32,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct PerfChangeDesc {
        domain: i32,
        from: i32,
        to: i32,
    }

    #[derive(Debug, Clone, Default)]
    struct VrUpdateDesc {
        started: bool,
        stopped: bool,
        rebuilt: bool,
        focus_changed: bool,
        user_present_changed: bool,
        user_present: bool,
        visibility_mask_changed_views: u32,
        performance_changes: Vec<PerfChangeDesc>,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct SpaceLocationDesc {
        pose: [f32; 7],
        position_valid: bool,
        orientation_valid: bool,
        position_tracked: bool,
        orientation_tracked: bool,
        sample_time_ns: i64,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct EyeViewDesc {
        pose: [f32; 7],
        angle_left: f32,
        angle_right: f32,
        angle_up: f32,
        angle_down: f32,
    }

    #[derive(Debug, Clone, Default)]
    struct LocatedViewsDesc {
        usable: bool,
        views: Vec<EyeViewDesc>,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct SwapchainDescBr {
        format: i64,
        width: u32,
        height: u32,
        array_size: u32,
        sample_count: u32,
        mip_count: u32,
        face_count: u32,
        color: bool,
        sampled: bool,
        foveation_density_map: bool,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct LayerDesc {
        /// 0 quad, 1 cylinder, 2 equirect, 3 equirect2, 4 cube.
        kind: u32,
        space: u32,
        /// 0 both, 1 left, 2 right.
        eyes: u32,
        swapchain: u32,
        array_index: u32,
        x: i32,
        y: i32,
        width: u32,
        height: u32,
        pose: [f32; 7],
        size: [f32; 2],
        bias: [f32; 2],
        radius: f32,
        central_angle: f32,
        aspect_ratio: f32,
        upper_vertical_angle: f32,
        lower_vertical_angle: f32,
        correct_chromatic_aberration: bool,
        blend_texture_source_alpha: bool,
        unpremultiplied_alpha: bool,
        inverted_alpha: bool,
        use_color_scale_bias: bool,
        color_scale: [f32; 4],
        color_bias: [f32; 4],
    }

    #[derive(Debug, Clone, Default)]
    struct MaskDesc {
        /// Two floats per vertex.
        vertices: Vec<f32>,
        indices: Vec<u32>,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct RenderModelInfoDesc {
        animatable_nodes: u32,
        cache_id: [u8; 16],
    }

    #[derive(Debug, Clone, Default)]
    struct RenderModelAssetDesc {
        gltf: Vec<u8>,
        node_names: Vec<String>,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct NodeStateDesc {
        pose: [f32; 7],
        visible: bool,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/shim.hpp");
        include!("sturdy_rs/vr_session.hpp");

        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;

        /// An engine with no window and no GPU, for tests of calls that need none.
        type DetachedEngine;
        fn detached_engine_new() -> UniquePtr<DetachedEngine>;
        fn detached_engine_view(engine: Pin<&mut DetachedEngine>) -> Pin<&mut EngineView>;

        // ---- actions ----
        fn vr_set_actions(engine: Pin<&mut EngineView>, sets: &Vec<ActionSetDesc>, actions: &Vec<ActionDesc>, profiles: &Vec<ProfileDesc>) -> Result<()>;
        fn vr_action_ready(engine: Pin<&mut EngineView>, action: u32) -> bool;
        fn vr_action_report(engine: Pin<&mut EngineView>) -> String;
        fn vr_sync_actions(engine: Pin<&mut EngineView>, sets: &[u32]) -> Result<()>;
        fn vr_get_boolean(engine: Pin<&mut EngineView>, action: u32, subaction: &str) -> Result<BooleanStateDesc>;
        fn vr_get_float(engine: Pin<&mut EngineView>, action: u32, subaction: &str) -> Result<FloatStateDesc>;
        fn vr_get_vector2(engine: Pin<&mut EngineView>, action: u32, subaction: &str) -> Result<Vector2StateDesc>;
        fn vr_pose_active(engine: Pin<&mut EngineView>, action: u32, subaction: &str) -> Result<bool>;
        fn vr_vibrate(engine: Pin<&mut EngineView>, action: u32, subaction: &str, duration_ns: i64, frequency_hz: f32, amplitude: f32) -> Result<()>;
        fn vr_stop_vibration(engine: Pin<&mut EngineView>, action: u32, subaction: &str) -> Result<()>;
        fn vr_current_profile(engine: Pin<&mut EngineView>, user_path: &str) -> Result<String>;
        fn vr_vibrate_parametric(engine: Pin<&mut EngineView>, action: u32, subaction: &str, effect: &ParametricDesc) -> Result<()>;
        fn vr_parametric_properties(engine: Pin<&mut EngineView>, action: u32, subaction: &str) -> Result<ParametricPropsDesc>;

        // ---- the runtime and headset ----
        fn vr_system_info(engine: Pin<&mut EngineView>) -> Result<SystemInfoDesc>;
        fn vr_view_config_views(engine: Pin<&mut EngineView>) -> Result<Vec<ViewConfigViewDesc>>;
        fn vr_blend_modes(engine: Pin<&mut EngineView>) -> Result<Vec<u32>>;
        fn vr_last_update(engine: Pin<&mut EngineView>) -> VrUpdateDesc;
        fn vr_session_generation(engine: Pin<&mut EngineView>) -> u32;
        fn vr_request_exit(engine: Pin<&mut EngineView>) -> Result<()>;

        // ---- spaces ----
        fn vr_space_create_reference(engine: Pin<&mut EngineView>, space_type: u32, offset: [f32; 7]) -> Result<u32>;
        fn vr_space_create_action(engine: Pin<&mut EngineView>, action: u32, subaction: &str, offset: [f32; 7]) -> Result<u32>;
        fn vr_space_destroy(engine: Pin<&mut EngineView>, id: u32) -> Result<()>;
        fn vr_space_locate(engine: Pin<&mut EngineView>, space: u32, base: u32, time_ns: i64, eye_gaze_sample_time: bool) -> Result<SpaceLocationDesc>;
        fn vr_spaces_locate(engine: Pin<&mut EngineView>, spaces: &[u32], base: u32, time_ns: i64) -> Result<Vec<SpaceLocationDesc>>;
        fn vr_locate_views(engine: Pin<&mut EngineView>, space: u32, time_ns: i64) -> Result<LocatedViewsDesc>;

        // ---- swapchains and layers ----
        fn vr_swapchain_formats(engine: Pin<&mut EngineView>) -> Result<Vec<i64>>;
        fn vr_swapchain_create(engine: Pin<&mut EngineView>, desc: &SwapchainDescBr) -> Result<u32>;
        fn vr_swapchain_destroy(engine: Pin<&mut EngineView>, id: u32) -> Result<()>;
        fn vr_swapchain_images(engine: Pin<&mut EngineView>, id: u32) -> Result<Vec<u64>>;
        fn vr_swapchain_acquire(engine: Pin<&mut EngineView>, id: u32) -> Result<u32>;
        fn vr_swapchain_wait(engine: Pin<&mut EngineView>, id: u32, timeout_ns: i64) -> Result<()>;
        fn vr_swapchain_release(engine: Pin<&mut EngineView>, id: u32) -> Result<()>;
        fn vr_end_frame_layers(engine: Pin<&mut EngineView>, near_z: f32, far_z: f32, reverse_z: bool, layers: &[LayerDesc]) -> Result<()>;

        // ---- masks and render models ----
        fn vr_visibility_mask(engine: Pin<&mut EngineView>, view: u32, mask_type: u32) -> Result<MaskDesc>;
        fn vr_render_model_ids(engine: Pin<&mut EngineView>) -> Result<Vec<u64>>;
        fn vr_render_model_create(engine: Pin<&mut EngineView>, runtime_id: u64, gltf_extensions: &Vec<String>) -> Result<u32>;
        fn vr_render_model_destroy(engine: Pin<&mut EngineView>, model: u32) -> Result<()>;
        fn vr_render_model_info(engine: Pin<&mut EngineView>, model: u32) -> Result<RenderModelInfoDesc>;
        fn vr_render_model_asset(engine: Pin<&mut EngineView>, cache_id: [u8; 16]) -> Result<RenderModelAssetDesc>;
        fn vr_render_model_node_states(engine: Pin<&mut EngineView>, model: u32, time_ns: i64) -> Result<Vec<NodeStateDesc>>;
        fn vr_render_model_user_paths(engine: Pin<&mut EngineView>, model: u32) -> Result<Vec<String>>;
        fn vr_render_model_space(engine: Pin<&mut EngineView>, model: u32) -> Result<u32>;
    }
}
