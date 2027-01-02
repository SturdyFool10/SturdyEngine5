//! Raw `cxx` bindings for engine calls that sit beside the larger subsystems: update hooks, device-change observers, presentation timing,
//! runtime settings, transform propagation, camera history, live VR settings, the gaze optics and the UI image cache.
//!
//! Surfaces are named by window id (`u64`), like the rest of the bridge.

#[cxx::bridge(namespace = "sturdy_rs::engine_control")]
pub mod ffi {
    /// `SFT::Core::PresentTimingFeedback`.
    #[derive(Debug, Clone, Copy, Default)]
    struct PresentTiming {
        /// False when the backend cannot report presentation timing; everything else is then unknown.
        available: bool,
        has_refresh_duration: bool,
        refresh_duration_seconds: f64,
        has_variable_refresh: bool,
        variable_refresh_active: bool,
        sample_count: u32,
        mean_display_interval: f64,
        display_interval_jitter: f64,
        max_display_interval: f64,
        missed_refreshes: u64,
        presents_reported: u64,
        last_present_id: u64,
        last_display_time_ns: u64,
        frame_to_display_estimate: f64,
    }

    /// The engine-level fields of the runtime configuration that can change on a running engine.
    #[derive(Debug, Clone, Default)]
    struct RuntimeSettings {
        /// 0 = the backend the engine is on, 1 Vulkan, 2 D3D12, 3 Metal, 4 WebGPU.
        graphics_backend: u8,
        /// A GPU id from the inventory; empty = the default choice.
        physical_device_id: String,
        enable_raytracing: bool,
        enable_shader_disk_cache: bool,
        enable_native_access: bool,
        /// Empty = keep "Shaders".
        shaders_directory: String,
        /// Empty = "Sturdy Engine 5".
        app_name: String,
    }

    #[derive(Debug, Clone, Default)]
    struct RuntimeSettingsOutcome {
        /// Empty on success.
        error: String,
        /// 0 no change, 1 hot applied, 2 surface recreated, 3 device recreated, 4 backend recreated, 5 unsupported.
        mode: u8,
        message: String,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct PropagationStats {
        roots: u32,
        children: u32,
        orphans: u32,
        cycles: u32,
    }

    /// One device change, as `DeviceChangeEvent`.
    #[derive(Debug, Clone, Default)]
    struct DeviceNotice {
        /// 0 switching (the old device is still alive), 1 switched, 2 recovered, 3 lost and unrecoverable; see `sturdy::device::DeviceChangeKind`.
        kind: u8,
        generation: u64,
        /// 1 Vulkan, 2 D3D12, 3 Metal, 4 WebGPU.
        backend: u8,
        adapter_name: String,
        message: String,
    }

    /// `SFT::XR::VrSettings` (without the feature list).
    #[derive(Debug, Clone, Default)]
    struct VrSettingsDesc {
        enabled: bool,
        application_name: String,
        enable_default_extensions: bool,
        disabled_extensions: Vec<String>,
        opt_in_extensions: Vec<String>,
        /// `XR::Feature` values: 0 runtime foveation, 1 debug utils, 2 frame synthesis.
        features: Vec<u32>,
        render_scale: f32,
        submit_depth: bool,
        /// 0 view, 1 local, 2 stage, 3 local floor.
        reference_space: u32,
        /// `XrEnvironmentBlendMode`: 1 opaque, 2 additive, 3 alpha blend.
        blend_mode: u32,
        /// -1 = the runtime's default, else 0 power savings, 1 sustained low, 2 sustained high, 3 boost.
        cpu_level: i32,
        gpu_level: i32,
        /// 0 off, 1 engine, 2 runtime.
        foveation: u32,
        /// 0 none, 1 low, 2 medium, 3 high.
        foveation_level: u32,
        foveation_dynamic: bool,
        foveation_eye_tracked: bool,
        eye_gaze: bool,
        track_left_hand: bool,
        track_right_hand: bool,
        /// 0 unobstructed, 1 conforming to the controller.
        hand_motion_range: u32,
    }

    #[derive(Debug, Clone, Default)]
    struct VrApplyOutcome {
        /// Empty on success.
        error: String,
        /// 0 no change, 1 in place, 2 rebuilt.
        mode: u8,
        changes: Vec<String>,
    }

    #[derive(Debug, Clone, Default)]
    struct VrInfo {
        /// 0 off, 1 waiting for a runtime, 2 starting, 3 running, 4 rebuilding.
        state: u8,
        status: String,
        /// 0 off, 1 engine, 2 runtime.
        effective_foveation: u8,
        sessions_created: u32,
        instances_created: u32,
    }

    /// One eye of a VR frame: pose (metres, quaternion x y z w) and OpenXR's signed field-of-view angles in radians.
    #[derive(Debug, Clone, Copy, Default)]
    struct VrEyeViewDesc {
        position: [f32; 3],
        orientation: [f32; 4],
        angle_left: f32,
        angle_right: f32,
        angle_up: f32,
        angle_down: f32,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct VrHandJointDesc {
        position: [f32; 3],
        orientation: [f32; 4],
        radius: f32,
        linear_velocity: [f32; 3],
        angular_velocity: [f32; 3],
        position_valid: bool,
        orientation_valid: bool,
        position_tracked: bool,
        orientation_tracked: bool,
        velocity_valid: bool,
    }

    #[derive(Debug, Clone, Default)]
    struct VrHandDesc {
        active: bool,
        /// 0 unknown, 1 unobstructed, 2 controller.
        source: u32,
        /// 26 joints, palm first.
        joints: Vec<VrHandJointDesc>,
    }

    #[derive(Debug, Clone, Default)]
    struct VrFrameDesc {
        /// False when VR is not running (nothing to end), or when `error` is set.
        began: bool,
        /// Empty on success.
        error: String,
        display_time_ns: i64,
        should_render: bool,
        views_usable: bool,
        width: u32,
        height: u32,
        array_layers: u32,
        views: Vec<VrEyeViewDesc>,
        /// Left, then right.
        hands: Vec<VrHandDesc>,
    }

    /// `SFT::Gaze::ViewOptics`.
    #[derive(Debug, Clone, Copy, Default)]
    struct ViewOptics {
        tan_left: f32,
        tan_right: f32,
        tan_up: f32,
        tan_down: f32,
        width_px: u32,
        height_px: u32,
    }

    /// `SFT::Gaze::DisplayGeometry`.
    #[derive(Debug, Clone, Copy, Default)]
    struct DisplayGeometry {
        width_mm: f32,
        height_mm: f32,
        viewing_distance_mm: f32,
        width_px: u32,
        height_px: u32,
    }

    /// `SFT::Gaze::DisplayRect`.
    #[derive(Debug, Clone, Copy, Default)]
    struct DisplayRect {
        x: f32,
        y: f32,
        width: f32,
        height: f32,
    }

    /// A pixel found for a direction; `visible` is false when the direction is behind the view.
    #[derive(Debug, Clone, Copy, Default)]
    struct PixelResult {
        visible: bool,
        pixel: [f32; 2],
    }

    #[derive(Debug, Clone, Default)]
    struct TextureResult {
        ok: bool,
        /// `SFT::Renderer::TextureHandle`'s value.
        value: u64,
        error_message: String,
    }

    extern "Rust" {
        type UpdateHookHandle;
        type DeviceObserverHandle;

        /// Called once per engine update, on the thread that runs `update`, with the scaled delta seconds.
        fn update_hook_call(handle: &mut UpdateHookHandle, delta_seconds: f64);
        /// Called for every device change, on the thread doing the change.
        fn device_observer_call(handle: &mut DeviceObserverHandle, notice: &DeviceNotice);
    }

    unsafe extern "C++" {
        include!("sturdy_rs/shim.hpp");
        include!("sturdy_rs/engine_control.hpp");

        #[namespace = "sturdy_rs"]
        type EngineView = crate::ffi::EngineView;

        fn engine_add_update_hook(engine: Pin<&mut EngineView>, hook: Box<UpdateHookHandle>) -> u64;
        fn engine_remove_update_hook(engine: Pin<&mut EngineView>, id: u64) -> bool;
        fn engine_add_device_observer(engine: Pin<&mut EngineView>, observer: Box<DeviceObserverHandle>) -> u64;
        fn engine_remove_device_observer(engine: Pin<&mut EngineView>, token: u64);

        fn engine_present_timing(engine: &EngineView, window_id: u64) -> PresentTiming;
        fn engine_apply_runtime_settings(engine: Pin<&mut EngineView>, window_id: u64, settings: &RuntimeSettings) -> RuntimeSettingsOutcome;
        fn engine_reset_camera_history(engine: Pin<&mut EngineView>, window_id: u64);
        fn engine_propagate_transforms(engine: Pin<&mut EngineView>) -> PropagationStats;

        fn vr_info(engine: Pin<&mut EngineView>) -> VrInfo;
        fn vr_settings(engine: Pin<&mut EngineView>) -> VrSettingsDesc;
        fn vr_set_settings(engine: Pin<&mut EngineView>, settings: &VrSettingsDesc) -> VrApplyOutcome;
        /// Starts a VR frame: eye views and tracked hands. Pair with `vr_end_frame`.
        fn vr_begin_frame(engine: Pin<&mut EngineView>) -> VrFrameDesc;
        /// Ends the frame; returns the error message, empty on success.
        fn vr_end_frame(engine: Pin<&mut EngineView>, near_z: f32, far_z: f32, reverse_z: bool) -> String;

        fn gaze_optics_from_display(display: &DisplayGeometry) -> ViewOptics;
        fn gaze_optics_from_fov(angle_left: f32, angle_right: f32, angle_up: f32, angle_down: f32, width_px: u32, height_px: u32) -> ViewOptics;
        fn gaze_direction_from_pixel(optics: &ViewOptics, pixel: [f32; 2]) -> [f32; 3];
        fn gaze_pixel_from_direction(optics: &ViewOptics, direction: [f32; 3]) -> PixelResult;
        fn gaze_angle_between_deg(a: [f32; 3], b: [f32; 3]) -> f32;
        fn gaze_pixels_per_degree(optics: &ViewOptics) -> f32;
        fn gaze_window_pixel_from_screen_point(screen_point: [f32; 2], display: &DisplayGeometry, window: &DisplayRect) -> [f32; 2];
        fn gaze_pixel_in_window(pixel: [f32; 2], window: &DisplayRect) -> bool;

        /// Loads (once, then cached) the image at `path` as a UI texture; `srgb` false for data such as normal maps.
        fn ui_image_cache_resolve(engine: Pin<&mut EngineView>, path: &str, srgb: bool) -> TextureResult;
        /// Forgets every cached image (the textures stay loaded while in use).
        fn ui_image_cache_clear(engine: Pin<&mut EngineView>);
    }
}

use std::panic::{catch_unwind, AssertUnwindSafe};

/// An engine update hook.
pub struct UpdateHookHandle {
    pub call: Box<dyn FnMut(f64) + Send>,
}

/// A device-change observer.
pub struct DeviceObserverHandle {
    pub call: Box<dyn FnMut(&ffi::DeviceNotice) + Send>,
}

fn update_hook_call(handle: &mut UpdateHookHandle, delta_seconds: f64) {
    guard("engine update hook", || (handle.call)(delta_seconds));
}

fn device_observer_call(handle: &mut DeviceObserverHandle, notice: &ffi::DeviceNotice) {
    guard("device observer", || (handle.call)(notice));
}

/// A panic must never unwind into the C++ frame that invoked this callback (undefined behavior), so it is reported and the process aborts instead.
fn guard<R>(what: &str, f: impl FnOnce() -> R) -> R {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(value) => value,
        Err(_) => {
            eprintln!("sturdy: a panic escaped the {what}; aborting (unwinding into C++ is undefined behavior)");
            std::process::abort();
        }
    }
}
