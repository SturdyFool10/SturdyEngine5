//! Engine calls that sit beside the larger subsystems: update hooks, device-change observers, presentation timing, runtime settings,
//! transform propagation, camera history, live VR settings, the gaze optics and the UI image cache.
//!
//! Most of it hangs off [`Engine`](crate::Engine) (`engine.add_update_hook(..)`, `engine.vr_set_settings(..)`); the gaze optics are pure functions in
//! [`gaze`]. Surfaces are named by window id, as in [`Engine::frame_timings`](crate::diagnostics::Diagnostics::frame_timings).

use sturdy_sys::engine_control::{ffi, DeviceObserverHandle, UpdateHookHandle};

use crate::assets::RendererTextureHandle;
use crate::device::{Backend, DeviceChange, DeviceChangeKind};

/// Identifies an update hook for [`Engine::remove_update_hook`].
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct UpdateHookId(u64);

/// Identifies a device observer for [`Engine::remove_device_observer`].
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct DeviceObserverId(u64);

/// Display-clock feedback for a surface: refresh cycle, fixed or variable refresh, and the measured intervals between displayed frames.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct PresentTiming {
    /// False when the backend cannot report presentation timing; everything else is then unknown.
    pub available: bool,
    /// The presentation engine's refresh cycle (the minimum cycle under variable refresh), in seconds.
    pub refresh_duration_seconds: Option<f64>,
    /// Whether variable refresh is active, when the presentation engine says.
    pub variable_refresh_active: Option<bool>,
    pub sample_count: u32,
    pub mean_display_interval: f64,
    /// Standard deviation of the display interval.
    pub display_interval_jitter: f64,
    pub max_display_interval: f64,
    /// Frames that stayed on screen more than 1.5 refresh cycles longer than intended on a fixed-refresh display.
    pub missed_refreshes: u64,
    pub presents_reported: u64,
    pub last_present_id: u64,
    /// `steady_clock` nanoseconds the newest reported present reached the display; 0 = none yet.
    pub last_display_time_ns: u64,
    /// Frame start to display, seconds (mean + 2 sigma over the recent window).
    pub frame_to_display_estimate: f64,
}

/// The engine-level settings that can change on a running engine.
#[derive(Debug, Clone, PartialEq)]
pub struct RuntimeSettings {
    /// `None` = the backend the engine is on now.
    pub graphics_backend: Option<Backend>,
    /// A GPU id from the inventory; empty = the default choice.
    pub physical_device_id: String,
    pub enable_raytracing: bool,
    pub enable_shader_disk_cache: bool,
    pub enable_native_access: bool,
    /// Empty keeps `Shaders`.
    pub shaders_directory: String,
    /// Empty is `Sturdy Engine 5`.
    pub app_name: String,
}

impl Default for RuntimeSettings {
    fn default() -> Self {
        Self {
            graphics_backend: None,
            physical_device_id: String::new(),
            enable_raytracing: false,
            enable_shader_disk_cache: true,
            enable_native_access: false,
            shaders_directory: String::new(),
            app_name: String::new(),
        }
    }
}

/// How a settings change took effect: the cheapest route that worked.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SettingApplyMode {
    NoChange,
    HotApplied,
    SurfaceRecreated,
    DeviceRecreated,
    BackendRecreated,
    Unsupported,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RuntimeSettingsResult {
    pub mode: SettingApplyMode,
    pub message: String,
}

/// What [`Engine::propagate_transforms`] touched.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct PropagationStats {
    pub roots: u32,
    pub children: u32,
    /// Children whose parent no longer exists; they now hang off the world.
    pub orphans: u32,
    /// Children that sat in a parent loop; they are placed relative to the world.
    pub cycles: u32,
}

impl crate::Engine<'_> {
    /// Runs `hook` once per update, after transforms propagate and before the update schedule, with the scaled delta seconds. At that moment
    /// nothing else touches the world, so the hook may change it directly. Hooks run in registration order on the thread that calls `update`.
    pub fn add_update_hook(&mut self, hook: impl FnMut(f64) + Send + 'static) -> UpdateHookId {
        UpdateHookId(ffi::engine_add_update_hook(self.view_mut(), Box::new(UpdateHookHandle { call: Box::new(hook) })))
    }

    /// Removes a hook; `false` for an unknown id. Safe from inside the hook itself.
    pub fn remove_update_hook(&mut self, id: UpdateHookId) -> bool {
        ffi::engine_remove_update_hook(self.view_mut(), id.0)
    }

    /// Calls `observer` for every device change, including [`DeviceChangeKind::Switching`] while the old device is still alive. It runs on the
    /// thread doing the change and must not switch devices itself.
    pub fn add_device_observer(&mut self, mut observer: impl FnMut(&DeviceChange) + Send + 'static) -> DeviceObserverId {
        let call = move |notice: &ffi::DeviceNotice| {
            observer(&DeviceChange {
                kind: match notice.kind {
                    0 => DeviceChangeKind::Switching,
                    1 => DeviceChangeKind::Switched,
                    2 => DeviceChangeKind::Recovered,
                    _ => DeviceChangeKind::LostUnrecoverable,
                },
                generation: notice.generation,
                backend: backend_from_code(notice.backend),
                adapter_name: notice.adapter_name.clone(),
                message: notice.message.clone(),
            });
        };
        DeviceObserverId(ffi::engine_add_device_observer(self.view_mut(), Box::new(DeviceObserverHandle { call: Box::new(call) })))
    }

    pub fn remove_device_observer(&mut self, id: DeviceObserverId) {
        ffi::engine_remove_device_observer(self.view_mut(), id.0);
    }

    /// Display-clock feedback for the surface of window `window_id`.
    pub fn present_timing(&self, window_id: u64) -> PresentTiming {
        let raw = ffi::engine_present_timing(self.view(), window_id);
        PresentTiming {
            available: raw.available,
            refresh_duration_seconds: raw.has_refresh_duration.then_some(raw.refresh_duration_seconds),
            variable_refresh_active: raw.has_variable_refresh.then_some(raw.variable_refresh_active),
            sample_count: raw.sample_count,
            mean_display_interval: raw.mean_display_interval,
            display_interval_jitter: raw.display_interval_jitter,
            max_display_interval: raw.max_display_interval,
            missed_refreshes: raw.missed_refreshes,
            presents_reported: raw.presents_reported,
            last_present_id: raw.last_present_id,
            last_display_time_ns: raw.last_display_time_ns,
            frame_to_display_estimate: raw.frame_to_display_estimate,
        }
    }

    /// Applies engine-level settings to the running engine, taking the cheapest route that works (hot apply, recreate the surface, the device or the
    /// backend). `window_id` is the primary window.
    pub fn apply_runtime_settings(&mut self, window_id: u64, settings: &RuntimeSettings) -> Result<RuntimeSettingsResult, String> {
        let raw = ffi::engine_apply_runtime_settings(
            self.view_mut(),
            window_id,
            &ffi::RuntimeSettings {
                graphics_backend: settings.graphics_backend.map_or(0, backend_to_code),
                physical_device_id: settings.physical_device_id.clone(),
                enable_raytracing: settings.enable_raytracing,
                enable_shader_disk_cache: settings.enable_shader_disk_cache,
                enable_native_access: settings.enable_native_access,
                shaders_directory: settings.shaders_directory.clone(),
                app_name: settings.app_name.clone(),
            },
        );
        if !raw.error.is_empty() {
            return Err(raw.error);
        }
        Ok(RuntimeSettingsResult {
            mode: match raw.mode {
                1 => SettingApplyMode::HotApplied,
                2 => SettingApplyMode::SurfaceRecreated,
                3 => SettingApplyMode::DeviceRecreated,
                4 => SettingApplyMode::BackendRecreated,
                5 => SettingApplyMode::Unsupported,
                _ => SettingApplyMode::NoChange,
            },
            message: raw.message,
        })
    }

    /// Forgets the temporal camera history kept for window `window_id`'s surface (a camera cut or teleport).
    pub fn reset_camera_history(&mut self, window_id: u64) {
        ffi::engine_reset_camera_history(self.view_mut(), window_id);
    }

    /// Recomputes every world transform driven by a `Transform`, parents first. `update` and render extraction already do this; call it after
    /// moving things outside a frame to see the result immediately.
    pub fn propagate_transforms(&mut self) -> PropagationStats {
        let raw = ffi::engine_propagate_transforms(self.view_mut());
        PropagationStats { roots: raw.roots, children: raw.children, orphans: raw.orphans, cycles: raw.cycles }
    }

    /// Loads (once, then cached) the image at `path` as a UI texture, for [`Ui::image`](crate::ui::Ui::image). It never blocks: the handle is valid
    /// at once, shows nothing until the first pass of the image is decoded, and then sharpens by itself. `srgb` is false for data such as normal maps.
    pub fn load_ui_image(&mut self, path: &str, srgb: bool) -> Result<RendererTextureHandle, String> {
        let raw = ffi::ui_image_cache_resolve(self.view_mut(), path, srgb);
        if raw.ok { Ok(RendererTextureHandle::from_raw(raw.value)) } else { Err(raw.error_message) }
    }

    /// Forgets every cached UI image.
    pub fn clear_ui_image_cache(&mut self) {
        ffi::ui_image_cache_clear(self.view_mut());
    }
}

fn backend_to_code(backend: Backend) -> u8 {
    match backend {
        Backend::Vulkan => 1,
        Backend::D3D12 => 2,
        Backend::Metal => 3,
        Backend::WebGpu => 4,
    }
}

fn backend_from_code(code: u8) -> Option<Backend> {
    match code {
        1 => Some(Backend::Vulkan),
        2 => Some(Backend::D3D12),
        3 => Some(Backend::Metal),
        4 => Some(Backend::WebGpu),
        _ => None,
    }
}

// -- VR --------------------------------------------------------------------------------------------------------------------------------------

/// What VR is doing.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum VrState {
    Off,
    WaitingForRuntime,
    Starting,
    Running,
    Rebuilding,
}

/// Something a VR application asks for that needs extensions that are off by default.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum VrFeature {
    /// The runtime drives foveation (`XR_FB_foveation` family). On by default already; listed so a title can state the dependency.
    RuntimeFoveation = 0,
    /// `XR_EXT_debug_utils`: the runtime's validation messages and object names in the engine log.
    DebugUtils = 1,
    /// `XR_EXT_frame_synthesis`: motion vectors and depth let the compositor synthesize frames.
    FrameSynthesis = 2,
}

impl VrFeature {
    fn from_u32(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::RuntimeFoveation),
            1 => Some(Self::DebugUtils),
            2 => Some(Self::FrameSynthesis),
            _ => None,
        }
    }
}

/// Who applies foveated (coarser-at-the-edges) shading.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum VrFoveationMode {
    Off = 0,
    /// The engine shades the periphery coarsely itself.
    Engine = 1,
    /// The OpenXR runtime does.
    #[default]
    Runtime = 2,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum VrReferenceSpace {
    /// Follows the head.
    View = 0,
    /// Seated: origin near where the session started.
    #[default]
    Local = 1,
    /// Standing: origin on the floor in the middle of the play area.
    Stage = 2,
    /// Like `Local`, with the origin on the floor under where the user started.
    LocalFloor = 3,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum VrBlendMode {
    #[default]
    Opaque = 1,
    Additive = 2,
    AlphaBlend = 3,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum VrPerfLevel {
    PowerSavings = 0,
    SustainedLow = 1,
    SustainedHigh = 2,
    Boost = 3,
}

/// VR as a live setting: none of it needs a restart.
#[derive(Debug, Clone, PartialEq)]
pub struct VrSettings {
    /// Turns VR on or off; with a headset present the engine moves its graphics device to one the OpenXR runtime takes part in creating.
    pub enabled: bool,
    pub application_name: String,
    /// Extension policy: fixed by OpenXR per instance, so a change rebuilds the instance (automatically, between frames).
    pub enable_default_extensions: bool,
    pub disabled_extensions: Vec<String>,
    pub opt_in_extensions: Vec<String>,
    /// Like the extension lists, a change rebuilds the instance.
    pub features: Vec<VrFeature>,
    pub render_scale: f32,
    pub submit_depth: bool,
    pub reference_space: VrReferenceSpace,
    pub blend_mode: VrBlendMode,
    /// `None` = the runtime's default.
    pub cpu_level: Option<VrPerfLevel>,
    pub gpu_level: Option<VrPerfLevel>,
    pub foveation: VrFoveationMode,
    /// 0 none, 1 low, 2 medium, 3 high.
    pub foveation_level: u32,
    pub foveation_dynamic: bool,
    pub foveation_eye_tracked: bool,
    pub eye_gaze: bool,
    pub track_left_hand: bool,
    pub track_right_hand: bool,
    /// `false` = unobstructed, `true` = fingers wrapped around the controller.
    pub hands_conform_to_controller: bool,
}

impl Default for VrSettings {
    fn default() -> Self {
        Self {
            enabled: false,
            application_name: "Sturdy application".to_owned(),
            enable_default_extensions: true,
            disabled_extensions: Vec::new(),
            opt_in_extensions: Vec::new(),
            features: Vec::new(),
            render_scale: 1.0,
            submit_depth: true,
            reference_space: VrReferenceSpace::Local,
            blend_mode: VrBlendMode::Opaque,
            cpu_level: None,
            gpu_level: None,
            foveation: VrFoveationMode::Runtime,
            foveation_level: 3,
            foveation_dynamic: false,
            foveation_eye_tracked: true,
            eye_gaze: true,
            track_left_hand: true,
            track_right_hand: true,
            hands_conform_to_controller: false,
        }
    }
}

/// How a VR settings change applied.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum VrApply {
    NoChange,
    /// Everything changed applied without rebuilding anything.
    InPlace(Vec<String>),
    /// The session (or, for an extension change, the instance) was rebuilt between frames.
    Rebuilt(Vec<String>),
}

/// A snapshot of the VR runtime.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VrInfo {
    pub state: VrState,
    /// A line about what VR is doing ("waiting for an OpenXR runtime", ...).
    pub status: String,
    /// The foveation in effect, which may differ from the setting when the runtime lacks it.
    pub effective_foveation: VrFoveationMode,
    /// OpenXR sessions and instances created so far (both count rebuilds).
    pub sessions_created: u32,
    pub instances_created: u32,
}

/// One eye of a VR frame: its pose in the settings' reference space (metres; quaternion x y z w; OpenXR's axes, +Y up and -Z forward) and its field of view
/// as OpenXR's signed angles in radians (`angle_left` and `angle_down` negative).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct VrEyeView {
    pub position: [f32; 3],
    pub orientation: [f32; 4],
    pub angle_left: f32,
    pub angle_right: f32,
    pub angle_up: f32,
    pub angle_down: f32,
}

/// One joint of a tracked hand.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct VrHandJoint {
    pub position: [f32; 3],
    pub orientation: [f32; 4],
    /// Metres.
    pub radius: f32,
    pub linear_velocity: [f32; 3],
    pub angular_velocity: [f32; 3],
    pub position_valid: bool,
    pub orientation_valid: bool,
    pub position_tracked: bool,
    pub orientation_tracked: bool,
    pub velocity_valid: bool,
}

/// What provides a hand's joints.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum VrHandSource {
    Unknown,
    /// The hand itself, seen by cameras.
    Unobstructed,
    /// The hand inferred from a held controller.
    Controller,
}

/// A tracked hand: 26 joints (`XR_EXT_hand_tracking`'s set: palm, wrist, then thumb, index, middle, ring and little fingers).
#[derive(Debug, Clone, PartialEq)]
pub struct VrHand {
    /// False when the hand is untracked or hand tracking is off; the joints are then meaningless.
    pub active: bool,
    pub source: VrHandSource,
    pub joints: Vec<VrHandJoint>,
}

/// One VR frame as poses. The runtime's native swapchain images are not exposed: the renderer does not draw into them yet (see `plans/vr-support.md`).
#[derive(Debug, Clone, PartialEq)]
pub struct VrFrame {
    /// When the frame will be shown, on the runtime's clock, nanoseconds.
    pub display_time_ns: i64,
    /// False while the headset is not visible: skip drawing and still call [`crate::Engine::vr_end_frame`].
    pub should_render: bool,
    /// The eye poses are trustworthy; false when tracking was lost this frame.
    pub views_usable: bool,
    pub width: u32,
    pub height: u32,
    pub array_layers: u32,
    /// Two for stereo, four for a quad-view headset.
    pub views: Vec<VrEyeView>,
    /// Left, then right.
    pub hands: Vec<VrHand>,
}

fn perf_from(level: i32) -> Option<VrPerfLevel> {
    match level {
        0 => Some(VrPerfLevel::PowerSavings),
        1 => Some(VrPerfLevel::SustainedLow),
        2 => Some(VrPerfLevel::SustainedHigh),
        3 => Some(VrPerfLevel::Boost),
        _ => None,
    }
}

fn foveation_from(mode: u32) -> VrFoveationMode {
    match mode {
        1 => VrFoveationMode::Engine,
        2 => VrFoveationMode::Runtime,
        _ => VrFoveationMode::Off,
    }
}

impl crate::Engine<'_> {
    /// What VR is doing now. Creates the VR runtime on first use (it stays off until [`VrSettings::enabled`]).
    pub fn vr_info(&mut self) -> VrInfo {
        let raw = ffi::vr_info(self.view_mut());
        VrInfo {
            state: match raw.state {
                1 => VrState::WaitingForRuntime,
                2 => VrState::Starting,
                3 => VrState::Running,
                4 => VrState::Rebuilding,
                _ => VrState::Off,
            },
            status: raw.status,
            effective_foveation: foveation_from(u32::from(raw.effective_foveation)),
            sessions_created: raw.sessions_created,
            instances_created: raw.instances_created,
        }
    }

    /// Starts a VR frame: where each eye is and what it sees, and the tracked hands. `Ok(None)` when VR is not running right now (off, waiting for a headset,
    /// rebuilding): there is nothing to end, so a render loop just skips. Every `Some` must be followed by [`Engine::vr_end_frame`](crate::Engine::vr_end_frame),
    /// on the thread that updates the engine.
    pub fn vr_begin_frame(&mut self) -> Result<Option<VrFrame>, String> {
        let raw = ffi::vr_begin_frame(self.view_mut());
        if !raw.error.is_empty() {
            return Err(raw.error);
        }
        if !raw.began {
            return Ok(None);
        }
        Ok(Some(VrFrame {
            display_time_ns: raw.display_time_ns,
            should_render: raw.should_render,
            views_usable: raw.views_usable,
            width: raw.width,
            height: raw.height,
            array_layers: raw.array_layers,
            views: raw
                .views
                .into_iter()
                .map(|view| VrEyeView {
                    position: view.position,
                    orientation: view.orientation,
                    angle_left: view.angle_left,
                    angle_right: view.angle_right,
                    angle_up: view.angle_up,
                    angle_down: view.angle_down,
                })
                .collect(),
            hands: raw
                .hands
                .into_iter()
                .map(|hand| VrHand {
                    active: hand.active,
                    source: match hand.source {
                        1 => VrHandSource::Unobstructed,
                        2 => VrHandSource::Controller,
                        _ => VrHandSource::Unknown,
                    },
                    joints: hand
                        .joints
                        .into_iter()
                        .map(|joint| VrHandJoint {
                            position: joint.position,
                            orientation: joint.orientation,
                            radius: joint.radius,
                            linear_velocity: joint.linear_velocity,
                            angular_velocity: joint.angular_velocity,
                            position_valid: joint.position_valid,
                            orientation_valid: joint.orientation_valid,
                            position_tracked: joint.position_tracked,
                            orientation_tracked: joint.orientation_tracked,
                            velocity_valid: joint.velocity_valid,
                        })
                        .collect(),
                })
                .collect(),
        }))
    }

    /// Ends the frame begun by [`Engine::vr_begin_frame`](crate::Engine::vr_begin_frame), submitting its projection layer. `near_z` and `far_z` are the depth planes
    /// the frame was drawn with (`0 < near_z < far_z`); `reverse_z` says depth was drawn reverse-Z.
    pub fn vr_end_frame(&mut self, near_z: f32, far_z: f32, reverse_z: bool) -> Result<(), String> {
        let error = ffi::vr_end_frame(self.view_mut(), near_z, far_z, reverse_z);
        if error.is_empty() {
            Ok(())
        } else {
            Err(error)
        }
    }

    /// The VR settings in effect.
    pub fn vr_settings(&mut self) -> VrSettings {
        let raw = ffi::vr_settings(self.view_mut());
        VrSettings {
            enabled: raw.enabled,
            application_name: raw.application_name,
            enable_default_extensions: raw.enable_default_extensions,
            disabled_extensions: raw.disabled_extensions,
            opt_in_extensions: raw.opt_in_extensions,
            features: raw.features.into_iter().filter_map(VrFeature::from_u32).collect(),
            render_scale: raw.render_scale,
            submit_depth: raw.submit_depth,
            reference_space: match raw.reference_space {
                0 => VrReferenceSpace::View,
                2 => VrReferenceSpace::Stage,
                3 => VrReferenceSpace::LocalFloor,
                _ => VrReferenceSpace::Local,
            },
            blend_mode: match raw.blend_mode {
                2 => VrBlendMode::Additive,
                3 => VrBlendMode::AlphaBlend,
                _ => VrBlendMode::Opaque,
            },
            cpu_level: perf_from(raw.cpu_level),
            gpu_level: perf_from(raw.gpu_level),
            foveation: foveation_from(raw.foveation),
            foveation_level: raw.foveation_level,
            foveation_dynamic: raw.foveation_dynamic,
            foveation_eye_tracked: raw.foveation_eye_tracked,
            eye_gaze: raw.eye_gaze,
            track_left_hand: raw.track_left_hand,
            track_right_hand: raw.track_right_hand,
            hands_conform_to_controller: raw.hand_motion_range == 1,
        }
    }

    /// Applies VR settings to the running engine; nothing needs a restart.
    pub fn vr_set_settings(&mut self, settings: &VrSettings) -> Result<VrApply, String> {
        let raw = ffi::vr_set_settings(
            self.view_mut(),
            &ffi::VrSettingsDesc {
                enabled: settings.enabled,
                application_name: settings.application_name.clone(),
                enable_default_extensions: settings.enable_default_extensions,
                disabled_extensions: settings.disabled_extensions.clone(),
                opt_in_extensions: settings.opt_in_extensions.clone(),
                features: settings.features.iter().map(|f| *f as u32).collect(),
                render_scale: settings.render_scale,
                submit_depth: settings.submit_depth,
                reference_space: settings.reference_space as u32,
                blend_mode: settings.blend_mode as u32,
                cpu_level: settings.cpu_level.map_or(-1, |level| level as i32),
                gpu_level: settings.gpu_level.map_or(-1, |level| level as i32),
                foveation: settings.foveation as u32,
                foveation_level: settings.foveation_level,
                foveation_dynamic: settings.foveation_dynamic,
                foveation_eye_tracked: settings.foveation_eye_tracked,
                eye_gaze: settings.eye_gaze,
                track_left_hand: settings.track_left_hand,
                track_right_hand: settings.track_right_hand,
                hand_motion_range: u32::from(settings.hands_conform_to_controller),
            },
        );
        if !raw.error.is_empty() {
            return Err(raw.error);
        }
        Ok(match raw.mode {
            1 => VrApply::InPlace(raw.changes),
            2 => VrApply::Rebuilt(raw.changes),
            _ => VrApply::NoChange,
        })
    }
}

// -- gaze optics -------------------------------------------------------------------------------------------------------------------------------

/// Turning a pixel into a direction and back, and the geometry of the displays a gaze is measured on.
pub mod gaze {
    use super::ffi;

    /// What one view sees: the tangents of its frustum edges and its size in pixels.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct ViewOptics {
        pub tan_left: f32,
        pub tan_right: f32,
        pub tan_up: f32,
        pub tan_down: f32,
        pub width_px: u32,
        pub height_px: u32,
    }

    /// A flat display the user looks at.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct DisplayGeometry {
        pub width_mm: f32,
        pub height_mm: f32,
        pub viewing_distance_mm: f32,
        pub width_px: u32,
        pub height_px: u32,
    }

    impl Default for DisplayGeometry {
        fn default() -> Self {
            Self { width_mm: 600.0, height_mm: 340.0, viewing_distance_mm: 650.0, width_px: 2560, height_px: 1440 }
        }
    }

    /// A window's rectangle on the display, in pixels.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct DisplayRect {
        pub x: f32,
        pub y: f32,
        pub width: f32,
        pub height: f32,
    }

    impl ViewOptics {
        fn from_ffi(raw: ffi::ViewOptics) -> Self {
            Self { tan_left: raw.tan_left, tan_right: raw.tan_right, tan_up: raw.tan_up, tan_down: raw.tan_down, width_px: raw.width_px, height_px: raw.height_px }
        }

        fn to_ffi(self) -> ffi::ViewOptics {
            ffi::ViewOptics {
                tan_left: self.tan_left,
                tan_right: self.tan_right,
                tan_up: self.tan_up,
                tan_down: self.tan_down,
                width_px: self.width_px,
                height_px: self.height_px,
            }
        }

        /// The optics of a flat display seen from its viewing distance.
        pub fn from_display(display: &DisplayGeometry) -> Self {
            Self::from_ffi(ffi::gaze_optics_from_display(&display.to_ffi()))
        }

        /// The optics from a field of view as OpenXR's four signed angles in radians: `angle_left` and `angle_down` are negative.
        pub fn from_fov(angle_left: f32, angle_right: f32, angle_up: f32, angle_down: f32, width_px: u32, height_px: u32) -> Self {
            Self::from_ffi(ffi::gaze_optics_from_fov(angle_left, angle_right, angle_up, angle_down, width_px, height_px))
        }

        /// The unit view-space direction of `pixel`.
        pub fn direction_from_pixel(&self, pixel: [f32; 2]) -> [f32; 3] {
            ffi::gaze_direction_from_pixel(&self.to_ffi(), pixel)
        }

        /// The pixel `direction` lands on; `None` when it is behind the view.
        pub fn pixel_from_direction(&self, direction: [f32; 3]) -> Option<[f32; 2]> {
            let raw = ffi::gaze_pixel_from_direction(&self.to_ffi(), direction);
            raw.visible.then_some(raw.pixel)
        }

        pub fn pixels_per_degree(&self) -> f32 {
            ffi::gaze_pixels_per_degree(&self.to_ffi())
        }
    }

    impl DisplayGeometry {
        fn to_ffi(self) -> ffi::DisplayGeometry {
            ffi::DisplayGeometry {
                width_mm: self.width_mm,
                height_mm: self.height_mm,
                viewing_distance_mm: self.viewing_distance_mm,
                width_px: self.width_px,
                height_px: self.height_px,
            }
        }
    }

    impl DisplayRect {
        fn to_ffi(self) -> ffi::DisplayRect {
            ffi::DisplayRect { x: self.x, y: self.y, width: self.width, height: self.height }
        }
    }

    /// The angle between two directions, in degrees.
    pub fn angle_between_deg(a: [f32; 3], b: [f32; 3]) -> f32 {
        ffi::gaze_angle_between_deg(a, b)
    }

    /// A normalized screen point (0..1 over the display) as a pixel inside `window`.
    pub fn window_pixel_from_screen_point(screen_point: [f32; 2], display: &DisplayGeometry, window: &DisplayRect) -> [f32; 2] {
        ffi::gaze_window_pixel_from_screen_point(screen_point, &display.to_ffi(), &window.to_ffi())
    }

    pub fn pixel_in_window(pixel: [f32; 2], window: &DisplayRect) -> bool {
        ffi::gaze_pixel_in_window(pixel, &window.to_ffi())
    }
}
