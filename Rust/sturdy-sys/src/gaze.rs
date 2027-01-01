//! Raw `cxx` bindings for the gaze service (`SFT::Gaze::global_service`) and foveation (`SFT::Gaze::build_rate_map`, `plan_view_rate_maps`).
//!
//! The service is process-wide, so nothing here takes an engine. Enum-like values cross as their `u32` numbering (`SourceKind`, `Space`, `EyeState`,
//! `ProviderStatus`); matrices as 16 column-major floats.

#[cxx::bridge(namespace = "sturdy_rs::gaze")]
pub mod ffi {
    /// One eye's ray, or the combined gaze.
    #[derive(Debug, Clone, Copy, Default)]
    struct GazeEyeDesc {
        valid: bool,
        origin: [f32; 3],
        direction: [f32; 3],
        openness: f32,
        pupil_diameter_mm: f32,
    }

    /// `SFT::Gaze::GazeSample`.
    #[derive(Debug, Clone, Copy, Default)]
    struct GazeSampleDesc {
        /// `SourceKind`: 0 none, 1 simulated, 2 display, 3 headset OpenXR, 4 headset vendor, 5 head forward, 6 external.
        source: u32,
        /// `Space`: 0 screen, 1 head, 2 tracking, 3 world.
        space: u32,
        display_id: u32,
        timestamp_ns: i64,
        valid: bool,
        confidence: f32,
        left: GazeEyeDesc,
        right: GazeEyeDesc,
        combined: GazeEyeDesc,
        screen_point: [f32; 2],
        has_screen_point: bool,
        convergence_distance_m: f32,
        blink: bool,
    }

    /// `SFT::Gaze::GazeState`.
    #[derive(Debug, Clone, Default)]
    struct GazeStateDesc {
        available: bool,
        sample: GazeSampleDesc,
        active_id: u32,
        active_name: String,
        /// `EyeState`: 0 lost, 1 blink, 2 fixation, 3 saccade, 4 pursuit.
        eye_state: u32,
        angular_velocity_dps: f32,
        fixation_duration_s: f32,
        sample_time_ns: i64,
        age_ns: i64,
        sequence: u64,
        direction_rate: [f32; 3],
    }

    /// `SFT::Gaze::Capabilities`.
    #[derive(Debug, Clone, Copy, Default)]
    struct GazeCapabilitiesDesc {
        per_eye: bool,
        eye_openness: bool,
        pupil_diameter: bool,
        origin_3d: bool,
        screen_point: bool,
        convergence_distance: bool,
        user_presence: bool,
        nominal_rate_hz: f32,
    }

    /// One row of `Service::providers`.
    #[derive(Debug, Clone, Default)]
    struct GazeProviderInfoDesc {
        id: u32,
        name: String,
        kind: u32,
        capabilities: GazeCapabilitiesDesc,
        /// `ProviderStatus`: 0 stopped, 1 starting, 2 running, 3 unavailable, 4 failed.
        status: u32,
        priority: i32,
        active: bool,
        /// Negative when the provider never delivered.
        age_ns: i64,
    }

    /// `SFT::Gaze::ServiceConfig` of the global service.
    #[derive(Debug, Clone, Copy, Default)]
    struct GazeServiceConfigDesc {
        stale_after_ns: i64,
        smooth: bool,
        min_cutoff_hz: f32,
        beta: f32,
        derivative_cutoff_hz: f32,
        saccade_enter_dps: f32,
        saccade_exit_dps: f32,
        fixation_enter_dps: f32,
        fixation_exit_dps: f32,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct GazeWorldRay {
        ok: bool,
        origin: [f32; 3],
        direction: [f32; 3],
    }

    /// `SFT::Gaze::FoveationConfig`, flattened: three rings and the periphery.
    #[derive(Debug, Clone, Copy, Default)]
    struct FoveationConfigDesc {
        ring_radius_deg: [f32; 3],
        ring_log2_width: [u8; 3],
        ring_log2_height: [u8; 3],
        periphery_log2_width: u8,
        periphery_log2_height: u8,
        max_log2: u8,
        tracking_error_deg: f32,
        latency_ms: f32,
        saccade_scale: f32,
        fallback_scale: f32,
    }

    /// `SFT::Gaze::RateMap`.
    #[derive(Debug, Clone, Default)]
    struct RateMapDesc {
        tiles_x: u32,
        tiles_y: u32,
        tile_width_px: u32,
        tile_height_px: u32,
        /// Row-major, top row first: `(log2_width << 2) | log2_height`.
        texels: Vec<u8>,
    }

    /// `SFT::Gaze::ViewFoveationTarget`, with the optics flattened.
    #[derive(Debug, Clone, Copy, Default)]
    struct FoveationTargetDesc {
        tan_left: f32,
        tan_right: f32,
        tan_up: f32,
        tan_down: f32,
        width_px: u32,
        height_px: u32,
        /// Takes the gaze sample's space to this view's space, column-major.
        space_to_view: [f32; 16],
    }

    /// `SFT::Gaze::RatePlan`.
    #[derive(Debug, Clone, Default)]
    struct RatePlanDesc {
        merged: bool,
        maps: Vec<RateMapDesc>,
        /// Three floats per target; empty when there was no usable gaze.
        gaze_directions: Vec<f32>,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/gaze.hpp");

        /// The gaze as the service last resolved it.
        fn gaze_get_state() -> GazeStateDesc;
        /// Feeds a measurement from a host's tracker into the shared external provider.
        fn gaze_submit(sample: &GazeSampleDesc);
        /// Looks for Tobii's Stream Engine and registers the display tracker. `why` says why not when false.
        fn gaze_enable_tobii(library_path: &str, display_id: u32, field_of_use: i32, why: &mut String) -> bool;
        fn gaze_providers() -> Vec<GazeProviderInfoDesc>;
        fn gaze_service_config() -> GazeServiceConfigDesc;
        /// The service's clock now, nanoseconds.
        fn gaze_now_ns() -> i64;

        /// Registers a provider fed by `gaze_push_submit`; returns its id (0 on failure).
        fn gaze_add_push_provider(name: &str, kind: u32, priority: i32, capabilities: &GazeCapabilitiesDesc) -> u32;
        /// Queues a sample on a provider from `gaze_add_push_provider`; false when the id is not one of those.
        fn gaze_push_submit(provider: u32, sample: &GazeSampleDesc) -> bool;
        /// Stops and forgets a provider. Any provider id may be removed.
        fn gaze_remove_provider(provider: u32);

        fn gaze_to_world(sample: &GazeSampleDesc, space_to_world: [f32; 16]) -> GazeWorldRay;
        fn gaze_direction_in_view(sample: &GazeSampleDesc, space_to_view: [f32; 16], fallback_distance_m: f32) -> [f32; 3];

        fn foveation_default_config() -> FoveationConfigDesc;
        /// `gaze_direction` is empty for "no usable gaze", else three floats in the view's space.
        #[allow(clippy::too_many_arguments)]
        fn foveation_build_rate_map(
            tan_left: f32,
            tan_right: f32,
            tan_up: f32,
            tan_down: f32,
            width_px: u32,
            height_px: u32,
            tile_width_px: u32,
            tile_height_px: u32,
            gaze_direction: &[f32],
            eye_state: u32,
            angular_velocity_dps: f32,
            config: &FoveationConfigDesc,
        ) -> RateMapDesc;
        #[allow(clippy::too_many_arguments)]
        fn foveation_plan_views(
            targets: &[FoveationTargetDesc],
            sample: &GazeSampleDesc,
            eye_state: u32,
            angular_velocity_dps: f32,
            config: &FoveationConfigDesc,
            tile_width_px: u32,
            tile_height_px: u32,
            layered_rate_images: bool,
            fallback_distance_m: f32,
        ) -> RatePlanDesc;
        /// The finest coverage of maps of the same size; an empty map when the sizes differ or none are given.
        fn foveation_merge_finest(maps: &[RateMapDesc]) -> RateMapDesc;
        /// The mean over tiles of 1 / fragment area; 1.0 is full rate everywhere (1 for an empty map).
        fn foveation_relative_cost(map: &RateMapDesc) -> f32;
    }
}
