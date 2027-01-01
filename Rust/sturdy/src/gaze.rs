//! Gaze and foveation (`SFT::Gaze`): one gaze for every source (a headset's eye tracker, an eye tracker on a flat display, a host's own tracker), and the
//! per-tile shading rates foveated rendering needs.
//!
//! The service is process-wide and advances once per engine update, so nothing here takes an engine.
//!
//! ```ignore
//! let state = sturdy::gaze::state();
//! if state.available {
//!     let direction = sturdy::gaze::direction_in_view(&state.sample, &eye_view_matrix, 2.0);
//!     let map = sturdy::gaze::foveation::build_rate_map(&optics, 16, 16, Some(direction), state.eye_state, state.angular_velocity_dps, &Default::default());
//! }
//! ```
//!
//! The pixel/direction helpers ([`ViewOptics`], [`DisplayGeometry`], [`DisplayRect`]) are the ones in [`crate::engine_control::gaze`], re-exported here.

use glam::{Mat4, Vec3};
use sturdy_sys::gaze::ffi;

pub use crate::engine_control::gaze::{angle_between_deg, pixel_in_window, window_pixel_from_screen_point, DisplayGeometry, DisplayRect, ViewOptics};

/// What produced a sample.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum SourceKind {
    #[default]
    None = 0,
    Simulated = 1,
    /// An eye tracker looking at a flat display.
    Display = 2,
    /// A headset's tracker through OpenXR.
    HeadsetOpenXr = 3,
    /// A headset's tracker through a vendor extension or SDK.
    HeadsetVendor = 4,
    /// No eye tracker: the head's forward direction stands in.
    HeadForward = 5,
    /// Samples handed in by a host.
    External = 6,
}

impl SourceKind {
    fn from_u32(value: u32) -> Self {
        match value {
            1 => Self::Simulated,
            2 => Self::Display,
            3 => Self::HeadsetOpenXr,
            4 => Self::HeadsetVendor,
            5 => Self::HeadForward,
            6 => Self::External,
            _ => Self::None,
        }
    }
}

/// The coordinate frame a sample's rays are in.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum Space {
    /// Only `screen_point` is meaningful (a display tracker).
    Screen = 0,
    /// Relative to the head: +X right, +Y up, -Z forward.
    #[default]
    Head = 1,
    /// The headset's tracking space (an OpenXR reference space).
    Tracking = 2,
    World = 3,
}

impl Space {
    fn from_u32(value: u32) -> Self {
        match value {
            0 => Self::Screen,
            2 => Self::Tracking,
            3 => Self::World,
            _ => Self::Head,
        }
    }
}

/// What the eyes are doing.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum EyeState {
    /// No usable gaze.
    #[default]
    Lost = 0,
    Blink = 1,
    /// At rest on a point: the time to resolve detail.
    Fixation = 2,
    /// A fast jump between fixations.
    Saccade = 3,
    /// Following a moving target slowly.
    Pursuit = 4,
}

impl EyeState {
    fn from_u32(value: u32) -> Self {
        match value {
            1 => Self::Blink,
            2 => Self::Fixation,
            3 => Self::Saccade,
            4 => Self::Pursuit,
            _ => Self::Lost,
        }
    }
}

/// Where a provider stands.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum ProviderStatus {
    #[default]
    Stopped = 0,
    Starting = 1,
    Running = 2,
    /// The device or extension is not here; will not recover without a change in setup.
    Unavailable = 3,
    /// Was running and failed; the service may restart it.
    Failed = 4,
}

impl ProviderStatus {
    fn from_u32(value: u32) -> Self {
        match value {
            1 => Self::Starting,
            2 => Self::Running,
            3 => Self::Unavailable,
            4 => Self::Failed,
            _ => Self::Stopped,
        }
    }
}

/// One eye's ray, or the combined (cyclopean) gaze.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EyeGaze {
    /// The eye was found and the ray is meaningful.
    pub valid: bool,
    /// Where the ray starts, in the sample's space, metres; zero for sources that report none.
    pub origin: [f32; 3],
    /// A unit vector; -Z when invalid.
    pub direction: [f32; 3],
    /// 0 (closed) to 1 (wide open); 1 when the source does not report it.
    pub openness: f32,
    /// Millimetres; 0 when unknown.
    pub pupil_diameter_mm: f32,
}

impl Default for EyeGaze {
    fn default() -> Self {
        Self { valid: false, origin: [0.0; 3], direction: [0.0, 0.0, -1.0], openness: 1.0, pupil_diameter_mm: 0.0 }
    }
}

impl EyeGaze {
    fn from_ffi(raw: ffi::GazeEyeDesc) -> Self {
        Self { valid: raw.valid, origin: raw.origin, direction: raw.direction, openness: raw.openness, pupil_diameter_mm: raw.pupil_diameter_mm }
    }

    fn to_ffi(self) -> ffi::GazeEyeDesc {
        ffi::GazeEyeDesc { valid: self.valid, origin: self.origin, direction: self.direction, openness: self.openness, pupil_diameter_mm: self.pupil_diameter_mm }
    }
}

/// One gaze measurement.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct GazeSample {
    pub source: SourceKind,
    pub space: Space,
    /// When the eyes looked there, nanoseconds on the engine's monotonic clock ([`now_ns`]); 0 lets the engine stamp the arrival time.
    pub timestamp_ns: i64,
    /// The measurement is usable at all.
    pub valid: bool,
    /// 0 (unreliable) to 1 (excellent).
    pub confidence: f32,
    pub left: EyeGaze,
    pub right: EyeGaze,
    /// Always filled when `valid`.
    pub combined: EyeGaze,
    /// Where the user looks on a flat display: normalized, (0,0) top-left, (1,1) bottom-right of display `display_id`.
    pub screen_point: [f32; 2],
    pub has_screen_point: bool,
    pub display_id: u32,
    /// Metres; 0 when unknown.
    pub convergence_distance_m: f32,
    /// Both eyes closed, as the source reports.
    pub blink: bool,
}

impl Default for GazeSample {
    fn default() -> Self {
        Self {
            source: SourceKind::External,
            space: Space::Head,
            timestamp_ns: 0,
            valid: false,
            confidence: 1.0,
            left: EyeGaze::default(),
            right: EyeGaze::default(),
            combined: EyeGaze::default(),
            screen_point: [0.5, 0.5],
            has_screen_point: false,
            display_id: 0,
            convergence_distance_m: 0.0,
            blink: false,
        }
    }
}

impl GazeSample {
    /// A valid sample looking along `direction` (unit, in `space`) from the origin: the quickest way to hand in a combined gaze.
    pub fn looking(space: Space, direction: Vec3) -> Self {
        let combined = EyeGaze { valid: true, direction: direction.normalize_or_zero().to_array(), ..EyeGaze::default() };
        Self { space, valid: true, combined, ..Self::default() }
    }

    fn from_ffi(raw: &ffi::GazeSampleDesc) -> Self {
        Self {
            source: SourceKind::from_u32(raw.source),
            space: Space::from_u32(raw.space),
            timestamp_ns: raw.timestamp_ns,
            valid: raw.valid,
            confidence: raw.confidence,
            left: EyeGaze::from_ffi(raw.left),
            right: EyeGaze::from_ffi(raw.right),
            combined: EyeGaze::from_ffi(raw.combined),
            screen_point: raw.screen_point,
            has_screen_point: raw.has_screen_point,
            display_id: raw.display_id,
            convergence_distance_m: raw.convergence_distance_m,
            blink: raw.blink,
        }
    }

    fn to_ffi(self) -> ffi::GazeSampleDesc {
        ffi::GazeSampleDesc {
            source: self.source as u32,
            space: self.space as u32,
            display_id: self.display_id,
            timestamp_ns: self.timestamp_ns,
            valid: self.valid,
            confidence: self.confidence,
            left: self.left.to_ffi(),
            right: self.right.to_ffi(),
            combined: self.combined.to_ffi(),
            screen_point: self.screen_point,
            has_screen_point: self.has_screen_point,
            convergence_distance_m: self.convergence_distance_m,
            blink: self.blink,
        }
    }
}

/// What a source can report.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Capabilities {
    pub per_eye: bool,
    pub eye_openness: bool,
    pub pupil_diameter: bool,
    /// Rays with a real origin (rather than directions from the head's centre).
    pub origin_3d: bool,
    pub screen_point: bool,
    pub convergence_distance: bool,
    pub user_presence: bool,
    /// Nominal sample rate in hertz; 0 when unknown.
    pub nominal_rate_hz: f32,
}

impl Capabilities {
    fn from_ffi(raw: ffi::GazeCapabilitiesDesc) -> Self {
        Self {
            per_eye: raw.per_eye,
            eye_openness: raw.eye_openness,
            pupil_diameter: raw.pupil_diameter,
            origin_3d: raw.origin_3d,
            screen_point: raw.screen_point,
            convergence_distance: raw.convergence_distance,
            user_presence: raw.user_presence,
            nominal_rate_hz: raw.nominal_rate_hz,
        }
    }

    fn to_ffi(self) -> ffi::GazeCapabilitiesDesc {
        ffi::GazeCapabilitiesDesc {
            per_eye: self.per_eye,
            eye_openness: self.eye_openness,
            pupil_diameter: self.pupil_diameter,
            origin_3d: self.origin_3d,
            screen_point: self.screen_point,
            convergence_distance: self.convergence_distance,
            user_presence: self.user_presence,
            nominal_rate_hz: self.nominal_rate_hz,
        }
    }
}

/// The gaze as the service last resolved it.
#[derive(Debug, Clone, PartialEq)]
pub struct GazeState {
    /// Some provider delivered a usable gaze recently.
    pub available: bool,
    /// The filtered sample of the active provider.
    pub sample: GazeSample,
    /// The active provider's id (0 when none).
    pub active_id: u32,
    pub active_name: String,
    pub eye_state: EyeState,
    /// Degrees per second.
    pub angular_velocity_dps: f32,
    pub fixation_duration_s: f32,
    /// The newest sample's time on the engine clock, nanoseconds.
    pub sample_time_ns: i64,
    /// How old the sample was at the last update.
    pub age_ns: i64,
    /// Counts samples taken in; lets a reader tell a new sample from a re-read.
    pub sequence: u64,
    /// Rate of change of the combined direction, radians per second.
    pub direction_rate: [f32; 3],
}

impl GazeState {
    /// The combined gaze direction extrapolated forward by `seconds` (latency compensation, clamped to 0..=0.1), unit length, in the sample's space.
    pub fn predicted_direction(&self, seconds: f32) -> [f32; 3] {
        let seconds = if seconds.is_finite() { seconds.clamp(0.0, 0.1) } else { 0.0 };
        let base = Vec3::from_array(self.sample.combined.direction);
        let predicted = base + Vec3::from_array(self.direction_rate) * seconds;
        let predicted = predicted.normalize_or_zero();
        if predicted == Vec3::ZERO {
            [0.0, 0.0, -1.0]
        } else {
            predicted.to_array()
        }
    }
}

/// The gaze right now.
pub fn state() -> GazeState {
    let raw = ffi::gaze_get_state();
    GazeState {
        available: raw.available,
        sample: GazeSample::from_ffi(&raw.sample),
        active_id: raw.active_id,
        active_name: raw.active_name,
        eye_state: EyeState::from_u32(raw.eye_state),
        angular_velocity_dps: raw.angular_velocity_dps,
        fixation_duration_s: raw.fixation_duration_s,
        sample_time_ns: raw.sample_time_ns,
        age_ns: raw.age_ns,
        sequence: raw.sequence,
        direction_rate: raw.direction_rate,
    }
}

/// Feeds a measurement from a tracker the host owns into the shared external provider: every consumer of gaze then sees it, ranked below the engine's own
/// headset and display trackers and above a simulation. A sample holding NaN or infinity is ignored.
pub fn submit(sample: &GazeSample) {
    ffi::gaze_submit(&sample.to_ffi());
}

/// The engine clock's now in nanoseconds: what [`GazeSample::timestamp_ns`] and the service use.
pub fn now_ns() -> i64 {
    ffi::gaze_now_ns()
}

/// Tobii's `tobii_field_of_use_t`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FieldOfUse {
    /// Games and apps.
    Interactive = 1,
    /// Research; needs a Tobii licence.
    Analytical = 2,
}

/// Looks for Tobii's Stream Engine runtime and, if it is installed, registers the eye tracker on the flat display as the engine's display gaze source. The
/// engine neither bundles nor links Tobii's SDK: a machine without it gets `Err` with the reason, which is an ordinary outcome.
///
/// `library_path` names the library (`None` tries `STURDY_TOBII_LIBRARY`, then the usual names); `display_id` is the display the tracker is mounted to.
pub fn enable_tobii(library_path: Option<&str>, display_id: u32, field_of_use: FieldOfUse) -> Result<(), String> {
    let mut why = String::new();
    if ffi::gaze_enable_tobii(library_path.unwrap_or(""), display_id, field_of_use as i32, &mut why) {
        Ok(())
    } else {
        Err(why)
    }
}

/// One row of [`providers`].
#[derive(Debug, Clone, PartialEq)]
pub struct ProviderInfo {
    pub id: u32,
    pub name: String,
    pub kind: SourceKind,
    pub capabilities: Capabilities,
    pub status: ProviderStatus,
    /// Higher wins when several are live.
    pub priority: i32,
    pub active: bool,
    /// Age of its newest sample at the last update; negative if it never delivered.
    pub age_ns: i64,
}

/// The providers and where each stands, for a settings screen. Allocates: not for per-frame use.
pub fn providers() -> Vec<ProviderInfo> {
    ffi::gaze_providers()
        .into_iter()
        .map(|raw| ProviderInfo {
            id: raw.id,
            name: raw.name,
            kind: SourceKind::from_u32(raw.kind),
            capabilities: Capabilities::from_ffi(raw.capabilities),
            status: ProviderStatus::from_u32(raw.status),
            priority: raw.priority,
            active: raw.active,
            age_ns: raw.age_ns,
        })
        .collect()
}

/// The tuning of the global service.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ServiceConfig {
    /// A provider whose newest sample is older than this is passed over for a lower-priority one.
    pub stale_after_ns: i64,
    /// Samples are filtered and classified; false passes them through untouched.
    pub smooth: bool,
    /// The One Euro filter.
    pub min_cutoff_hz: f32,
    pub beta: f32,
    pub derivative_cutoff_hz: f32,
    /// The velocity thresholds (degrees per second) of the eye-state classifier.
    pub saccade_enter_dps: f32,
    pub saccade_exit_dps: f32,
    pub fixation_enter_dps: f32,
    pub fixation_exit_dps: f32,
}

/// The configuration the global service was created with.
pub fn service_config() -> ServiceConfig {
    let raw = ffi::gaze_service_config();
    ServiceConfig {
        stale_after_ns: raw.stale_after_ns,
        smooth: raw.smooth,
        min_cutoff_hz: raw.min_cutoff_hz,
        beta: raw.beta,
        derivative_cutoff_hz: raw.derivative_cutoff_hz,
        saccade_enter_dps: raw.saccade_enter_dps,
        saccade_exit_dps: raw.saccade_exit_dps,
        fixation_enter_dps: raw.fixation_enter_dps,
        fixation_exit_dps: raw.fixation_exit_dps,
    }
}

/// A provider of its own, fed by [`PushProvider::submit`]: a second tracker, a network bridge, a test. It is registered with the global service on creation
/// and removed when dropped. (For a single host tracker, [`submit`] is simpler.)
#[derive(Debug)]
pub struct PushProvider {
    id: u32,
}

impl PushProvider {
    /// Registers a provider. Higher `priority` wins when several are live (the engine uses 30 for a headset, 20 for a display tracker, 10 for
    /// [`submit`]'s provider, 0 for a simulation). Returns `None` when the service refused it.
    pub fn new(name: &str, kind: SourceKind, priority: i32, capabilities: Capabilities) -> Option<Self> {
        let id = ffi::gaze_add_push_provider(name, kind as u32, priority, &capabilities.to_ffi());
        (id != 0).then_some(Self { id })
    }

    /// The id in [`providers`].
    pub fn id(&self) -> u32 {
        self.id
    }

    /// Queues a sample; its `source` becomes this provider's kind. False when the sample holds NaN or infinity.
    pub fn submit(&self, sample: &GazeSample) -> bool {
        ffi::gaze_push_submit(self.id, &sample.to_ffi())
    }
}

impl Drop for PushProvider {
    fn drop(&mut self) {
        ffi::gaze_remove_provider(self.id);
    }
}

/// Stops and forgets any provider by id, including one the engine registered itself (a headset's or a display tracker's).
pub fn remove_provider(id: u32) {
    ffi::gaze_remove_provider(id);
}

/// A ray in world space.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct WorldRay {
    pub origin: [f32; 3],
    pub direction: [f32; 3],
}

/// A sample's combined ray in world space. `space_to_world` takes the sample's space to the world (the rig pose for a tracking-space sample, the head pose for
/// a head-space one); a world-space sample ignores it. `None` for a screen-space or invalid sample.
pub fn to_world(sample: &GazeSample, space_to_world: &Mat4) -> Option<WorldRay> {
    let raw = ffi::gaze_to_world(&sample.to_ffi(), space_to_world.to_cols_array());
    raw.ok.then_some(WorldRay { origin: raw.origin, direction: raw.direction })
}

/// A sample's gaze direction as seen from one view (an eye's, a camera's): the point the eyes converge on, in that view's space. `space_to_view` takes the
/// sample's space to the view's; `fallback_distance_m` is used when the sample reports no convergence distance (zero or less: direction only, right for an
/// OpenXR eye gaze pose). A unit vector; -Z for an invalid sample.
pub fn direction_in_view(sample: &GazeSample, space_to_view: &Mat4, fallback_distance_m: f32) -> [f32; 3] {
    ffi::gaze_direction_in_view(&sample.to_ffi(), space_to_view.to_cols_array(), fallback_distance_m)
}

/// Gaze-driven foveated rendering as data: for each tile of a render target, how coarsely it may be shaded given where the user looks.
pub mod foveation {
    use super::{ffi, EyeState, GazeSample, ViewOptics};
    use glam::Mat4;

    /// One ring of a profile: out to `radius_deg` from the gaze, fragments are `1 << log2_width` by `1 << log2_height` pixels.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct Ring {
        pub radius_deg: f32,
        pub log2_width: u8,
        pub log2_height: u8,
    }

    /// Rings and error margins.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct FoveationConfig {
        /// From the inside out; each ring should be at least as coarse as the one before.
        pub rings: [Ring; 3],
        /// A tile beyond the last ring uses this (its radius is unused).
        pub periphery: Ring,
        /// The coarsest fragment the hardware supports per axis (2 for 4x4, 1 for 2x2, 0 disables foveation).
        pub max_log2: u8,
        /// Added to every radius: the tracker's accuracy.
        pub tracking_error_deg: f32,
        /// Time between the gaze sample and the frame reaching the display.
        pub latency_ms: f32,
        /// Radii grow by this factor during a saccade.
        pub saccade_scale: f32,
        /// With no usable gaze, a fixed profile centred on the view with radii scaled by this.
        pub fallback_scale: f32,
    }

    impl Default for FoveationConfig {
        /// The engine's defaults: rings at 6, 18 and 35 degrees, up to 4x4 in the periphery.
        fn default() -> Self {
            Self::from_ffi(ffi::foveation_default_config())
        }
    }

    impl FoveationConfig {
        fn from_ffi(raw: ffi::FoveationConfigDesc) -> Self {
            let ring = |i: usize| Ring { radius_deg: raw.ring_radius_deg[i], log2_width: raw.ring_log2_width[i], log2_height: raw.ring_log2_height[i] };
            Self {
                rings: [ring(0), ring(1), ring(2)],
                periphery: Ring { radius_deg: 0.0, log2_width: raw.periphery_log2_width, log2_height: raw.periphery_log2_height },
                max_log2: raw.max_log2,
                tracking_error_deg: raw.tracking_error_deg,
                latency_ms: raw.latency_ms,
                saccade_scale: raw.saccade_scale,
                fallback_scale: raw.fallback_scale,
            }
        }

        fn to_ffi(self) -> ffi::FoveationConfigDesc {
            ffi::FoveationConfigDesc {
                ring_radius_deg: [self.rings[0].radius_deg, self.rings[1].radius_deg, self.rings[2].radius_deg],
                ring_log2_width: [self.rings[0].log2_width, self.rings[1].log2_width, self.rings[2].log2_width],
                ring_log2_height: [self.rings[0].log2_height, self.rings[1].log2_height, self.rings[2].log2_height],
                periphery_log2_width: self.periphery.log2_width,
                periphery_log2_height: self.periphery.log2_height,
                max_log2: self.max_log2,
                tracking_error_deg: self.tracking_error_deg,
                latency_ms: self.latency_ms,
                saccade_scale: self.saccade_scale,
                fallback_scale: self.fallback_scale,
            }
        }
    }

    /// Shading rates per tile.
    #[derive(Debug, Clone, PartialEq, Default)]
    pub struct RateMap {
        pub tiles_x: u32,
        pub tiles_y: u32,
        pub tile_width_px: u32,
        pub tile_height_px: u32,
        /// Row-major, top row first: `(log2_width << 2) | log2_height` (see [`RateMap::pack`]).
        pub texels: Vec<u8>,
    }

    impl RateMap {
        fn from_ffi(raw: ffi::RateMapDesc) -> Self {
            Self { tiles_x: raw.tiles_x, tiles_y: raw.tiles_y, tile_width_px: raw.tile_width_px, tile_height_px: raw.tile_height_px, texels: raw.texels }
        }

        fn to_ffi(&self) -> ffi::RateMapDesc {
            ffi::RateMapDesc {
                tiles_x: self.tiles_x,
                tiles_y: self.tiles_y,
                tile_width_px: self.tile_width_px,
                tile_height_px: self.tile_height_px,
                texels: self.texels.clone(),
            }
        }

        /// The packed rate of a tile, or `None` outside the map.
        pub fn texel(&self, tile_x: u32, tile_y: u32) -> Option<u8> {
            if tile_x >= self.tiles_x || tile_y >= self.tiles_y {
                return None;
            }
            self.texels.get(tile_y as usize * self.tiles_x as usize + tile_x as usize).copied()
        }

        /// Packs a shading rate as `(log2_width << 2) | log2_height`, each 0..=2 (1, 2 or 4 pixels per shaded sample).
        pub fn pack(log2_width: u8, log2_height: u8) -> u8 {
            (log2_width << 2) | log2_height
        }

        /// The horizontal log2 rate (0 full, 1 two pixels, 2 four) of a packed texel.
        pub fn log2_width_of(texel: u8) -> u8 {
            (texel >> 2) & 3
        }

        /// The vertical log2 rate of a packed texel.
        pub fn log2_height_of(texel: u8) -> u8 {
            texel & 3
        }

        /// The mean over tiles of 1 / fragment area: 1.0 is full resolution everywhere (1 for an empty map).
        pub fn relative_cost(&self) -> f32 {
            ffi::foveation_relative_cost(&self.to_ffi())
        }
    }

    /// Builds the tile rate map for a view. `gaze_direction` is the gaze in the view's own space (see [`super::direction_in_view`]), or `None` for "no usable
    /// gaze" (a fixed profile centred on the view). An empty map comes back for bad optics or a zero tile size.
    pub fn build_rate_map(
        optics: &ViewOptics,
        tile_width_px: u32,
        tile_height_px: u32,
        gaze_direction: Option<[f32; 3]>,
        eye_state: EyeState,
        angular_velocity_dps: f32,
        config: &FoveationConfig,
    ) -> RateMap {
        let gaze = gaze_direction.unwrap_or([0.0; 3]);
        let gaze: &[f32] = if gaze_direction.is_some() { &gaze } else { &[] };
        RateMap::from_ffi(ffi::foveation_build_rate_map(
            optics.tan_left,
            optics.tan_right,
            optics.tan_up,
            optics.tan_down,
            optics.width_px,
            optics.height_px,
            tile_width_px,
            tile_height_px,
            gaze,
            eye_state as u32,
            angular_velocity_dps,
            &config.to_ffi(),
        ))
    }

    /// One display (an eye of a headset) a map is wanted for.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct Target {
        /// The display's field of view edges and render-target size.
        pub optics: ViewOptics,
        /// Takes the gaze sample's space to this view's space (an eye's view matrix for a tracking-space sample).
        pub space_to_view: Mat4,
    }

    /// What the shading-rate hardware allows.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct PlanOptions {
        pub tile_width_px: u32,
        pub tile_height_px: u32,
        /// The device can use a different rate image layer per array layer of a multiview target; when false the maps are merged.
        pub layered_rate_images: bool,
        /// Fixation distance to assume when the sample has none; zero or less uses the direction alone.
        pub fallback_distance_m: f32,
    }

    impl Default for PlanOptions {
        fn default() -> Self {
            Self { tile_width_px: 16, tile_height_px: 16, layered_rate_images: true, fallback_distance_m: 0.0 }
        }
    }

    /// The rate maps for a set of displays.
    #[derive(Debug, Clone, PartialEq, Default)]
    pub struct RatePlan {
        /// One map per target, or (when `merged`) a single map valid for every target.
        pub maps: Vec<RateMap>,
        pub merged: bool,
        /// The gaze direction used for each target, in that target's space; empty when there was no usable gaze.
        pub gaze_directions: Vec<[f32; 3]>,
    }

    /// Builds the foveation maps for every display of a headset from one gaze, projecting the gaze into each display through that display's own optics. Where
    /// the hardware cannot take one rate image per eye the maps are merged, finest wins. An empty plan comes back for no targets or bad optics.
    pub fn plan_views(targets: &[Target], sample: &GazeSample, eye_state: EyeState, angular_velocity_dps: f32, config: &FoveationConfig, options: &PlanOptions) -> RatePlan {
        let raw_targets: Vec<ffi::FoveationTargetDesc> = targets
            .iter()
            .map(|target| ffi::FoveationTargetDesc {
                tan_left: target.optics.tan_left,
                tan_right: target.optics.tan_right,
                tan_up: target.optics.tan_up,
                tan_down: target.optics.tan_down,
                width_px: target.optics.width_px,
                height_px: target.optics.height_px,
                space_to_view: target.space_to_view.to_cols_array(),
            })
            .collect();
        let raw = ffi::foveation_plan_views(
            &raw_targets,
            &sample.to_ffi(),
            eye_state as u32,
            angular_velocity_dps,
            &config.to_ffi(),
            options.tile_width_px,
            options.tile_height_px,
            options.layered_rate_images,
            options.fallback_distance_m,
        );
        RatePlan {
            merged: raw.merged,
            maps: raw.maps.into_iter().map(RateMap::from_ffi).collect(),
            gaze_directions: raw.gaze_directions.chunks_exact(3).map(|c| [c[0], c[1], c[2]]).collect(),
        }
    }

    /// The finest coverage of several maps of the same size: each tile takes the rate of the map that wants it shaded most finely. An empty map if the sizes
    /// differ or none were given.
    pub fn merge_finest(maps: &[RateMap]) -> RateMap {
        let raw: Vec<ffi::RateMapDesc> = maps.iter().map(RateMap::to_ffi).collect();
        RateMap::from_ffi(ffi::foveation_merge_finest(&raw))
    }
}
