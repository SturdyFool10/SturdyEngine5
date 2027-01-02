//! The OpenXR session objects of the engine's VR runtime: input actions and haptics, spaces, swapchains, layers, visibility masks, render models, and what
//! the runtime and headset are. `Engine::vr_session()` is the way in; the frame loop itself (`vr_begin_frame` / `vr_end_frame`) and the settings are on
//! [`Engine`](crate::Engine).
//!
//! ```ignore
//! let mut vr = engine.vr_session();
//! vr.set_actions(
//!     &[ActionSet::new("play", "Play")],
//!     &[Action::new(0, ActionType::Boolean, "jump", "Jump")],
//!     &[Profile::new("/interaction_profiles/khr/simple_controller").bind(0, "/user/hand/right/input/select/click")],
//! )?;
//! // ... once the session runs:
//! let jump = vr.boolean(0, None)?;
//! ```
//!
//! Spaces, swapchains and render models belong to one OpenXR session. When the session is rebuilt (a setting changes, it is lost, the device is replaced, or
//! new actions are declared) their ids stop working and calls say so; [`VrSession::session_generation`] changes each time. Space id `0` is the runtime's own
//! reference space (the one frame poses are in). Poses are a [`Pose`]: a position and a rotation.

use core::pin::Pin;

use glam::{Quat, Vec3};
use sturdy_sys::vr_session::ffi;
use sturdy_sys::EngineView;

use crate::engine_control::VrEyeView;

/// What went wrong: the reason, in words (a mistake in the arguments, no session running, or the runtime refusing).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VrError(pub String);

impl std::fmt::Display for VrError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for VrError {}

impl From<cxx::Exception> for VrError {
    fn from(e: cxx::Exception) -> Self {
        Self(e.what().to_owned())
    }
}

/// A position and a rotation.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Pose {
    pub position: Vec3,
    pub orientation: Quat,
}

impl Default for Pose {
    fn default() -> Self {
        Self { position: Vec3::ZERO, orientation: Quat::IDENTITY }
    }
}

impl Pose {
    pub fn new(position: Vec3, orientation: Quat) -> Self {
        Self { position, orientation }
    }

    fn to_array(self) -> [f32; 7] {
        let q = self.orientation;
        [self.position.x, self.position.y, self.position.z, q.x, q.y, q.z, q.w]
    }

    fn from_array(v: [f32; 7]) -> Self {
        Self { position: Vec3::new(v[0], v[1], v[2]), orientation: Quat::from_xyzw(v[3], v[4], v[5], v[6]) }
    }
}

// ---- actions ---------------------------------------------------------------------------------------------------------------------------------

/// What an action reads or does.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum ActionType {
    Boolean = 0,
    Float = 1,
    Vector2 = 2,
    Pose = 3,
    Haptic = 4,
}

/// A group of actions that are active together.
#[derive(Debug, Clone, PartialEq)]
pub struct ActionSet {
    /// OpenXR names: lower-case letters, digits, `-`, `_` and `.`.
    pub name: String,
    pub localized_name: String,
    pub priority: u32,
}

impl ActionSet {
    pub fn new(name: &str, localized_name: &str) -> Self {
        Self { name: name.to_owned(), localized_name: localized_name.to_owned(), priority: 0 }
    }
}

/// One action. Actions are named by their index in the list given to [`VrSession::set_actions`].
#[derive(Debug, Clone, PartialEq)]
pub struct Action {
    /// Index into the action sets given with it.
    pub set: u32,
    pub kind: ActionType,
    pub name: String,
    pub localized_name: String,
    /// User paths the action is split by (`"/user/hand/left"`, ...).
    pub subaction_paths: Vec<String>,
}

impl Action {
    pub fn new(set: u32, kind: ActionType, name: &str, localized_name: &str) -> Self {
        Self { set, kind, name: name.to_owned(), localized_name: localized_name.to_owned(), subaction_paths: Vec::new() }
    }

    pub fn subaction(mut self, path: &str) -> Self {
        self.subaction_paths.push(path.to_owned());
        self
    }
}

/// A suggested binding of an action (by index) to an input path.
#[derive(Debug, Clone, PartialEq)]
pub struct Binding {
    pub action: u32,
    pub path: String,
}

/// A d-pad made from a thumbstick or trackpad.
#[derive(Debug, Clone, PartialEq)]
pub struct DpadBinding {
    pub binding_path: String,
    /// The action set the d-pad's virtual paths belong to.
    pub set: u32,
    pub force_threshold: f32,
    pub force_threshold_released: f32,
    pub center_region: f32,
    /// Radians.
    pub wedge_angle: f32,
    pub sticky: bool,
}

/// The suggested bindings for one kind of controller.
#[derive(Debug, Clone, PartialEq)]
pub struct Profile {
    pub path: String,
    /// An extension the profile needs; the profile is skipped when the runtime lacks it.
    pub required_extension: Option<String>,
    pub bindings: Vec<Binding>,
    pub dpad_bindings: Vec<DpadBinding>,
}

impl Profile {
    pub fn new(path: &str) -> Self {
        Self { path: path.to_owned(), required_extension: None, bindings: Vec::new(), dpad_bindings: Vec::new() }
    }

    pub fn bind(mut self, action: u32, path: &str) -> Self {
        self.bindings.push(Binding { action, path: path.to_owned() });
        self
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BooleanState {
    pub active: bool,
    pub value: bool,
    /// Changed since the last sync.
    pub changed: bool,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct FloatState {
    pub value: f32,
    pub active: bool,
    pub changed: bool,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Vector2State {
    pub value: [f32; 2],
    pub active: bool,
    pub changed: bool,
}

/// Which frame of a haptic stream an effect is.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum HapticStreamFrame {
    #[default]
    None = 0,
    First = 1,
    Intermediate = 2,
    Last = 3,
}

/// A parametric haptic effect (`XR_EXT_haptic_parametric`): amplitude and frequency envelopes (time in nanoseconds, value) plus transients.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct ParametricHaptic {
    pub amplitude: Vec<(i64, f32)>,
    pub frequency: Vec<(i64, f32)>,
    /// `(time, amplitude, frequency)`.
    pub transients: Vec<(i64, f32, f32)>,
    pub min_frequency_hz: f32,
    pub max_frequency_hz: f32,
    pub stream_frame: HapticStreamFrame,
}

/// What a device offers for parametric haptics.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ParametricProperties {
    pub ideal_rate_ns: i64,
    pub minimum_first_frame_ns: i64,
    pub min_frequency_hz: f32,
    pub max_frequency_hz: f32,
}

// ---- the runtime and headset -----------------------------------------------------------------------------------------------------------------

/// The OpenXR session's state.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SessionState {
    Unknown,
    Idle,
    Ready,
    Synchronized,
    Visible,
    Focused,
    Stopping,
    LossPending,
    Exiting,
}

impl SessionState {
    fn from_u32(value: u32) -> Self {
        match value {
            1 => Self::Idle,
            2 => Self::Ready,
            3 => Self::Synchronized,
            4 => Self::Visible,
            5 => Self::Focused,
            6 => Self::Stopping,
            7 => Self::LossPending,
            8 => Self::Exiting,
            _ => Self::Unknown,
        }
    }
}

/// What the OpenXR runtime and headset are.
#[derive(Debug, Clone, PartialEq)]
pub struct SystemInfo {
    pub name: String,
    pub runtime_name: String,
    pub runtime_version: u64,
    pub enabled_extensions: Vec<String>,
    pub vendor_id: u32,
    pub max_swapchain_width: u32,
    pub max_swapchain_height: u32,
    pub max_layers: u32,
    /// `Unknown` without a session.
    pub session_state: SessionState,
    pub orientation_tracking: bool,
    pub position_tracking: bool,
    pub eye_gaze_interaction: bool,
    pub user_presence: bool,
    pub foveation_eye_tracked: bool,
    pub hand_tracking: bool,
    pub haptic_parametric: bool,
}

/// One view of the headset's view configuration: the sizes the runtime recommends and allows per eye.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ViewConfigView {
    pub recommended_width: u32,
    pub recommended_height: u32,
    pub recommended_samples: u32,
    pub max_width: u32,
    pub max_height: u32,
    pub max_samples: u32,
}

/// What the last runtime update reported.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VrUpdate {
    pub started: bool,
    pub stopped: bool,
    pub rebuilt: bool,
    pub focus_changed: bool,
    pub user_present_changed: bool,
    pub user_present: bool,
    /// A bit per view whose visibility mask changed.
    pub visibility_mask_changed_views: u32,
    /// `(domain, from, to)` thermal level changes (raw `XrPerfSettings` values).
    pub performance_changes: Vec<(i32, i32, i32)>,
}

// ---- spaces, swapchains, layers --------------------------------------------------------------------------------------------------------------

/// A space's id (0 is the runtime's own reference space).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct SpaceId(pub u32);

impl SpaceId {
    /// The runtime's reference space, the one frame poses are in.
    pub const REFERENCE: SpaceId = SpaceId(0);
}

/// The kind of reference space.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum ReferenceSpaceKind {
    View = 0,
    Local = 1,
    Stage = 2,
    LocalFloor = 3,
}

/// Where a space is, relative to another.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct SpaceLocation {
    pub pose: Pose,
    pub position_valid: bool,
    pub orientation_valid: bool,
    pub position_tracked: bool,
    pub orientation_tracked: bool,
    pub sample_time_ns: i64,
}

impl SpaceLocation {
    fn from_ffi(raw: ffi::SpaceLocationDesc) -> Self {
        Self {
            pose: Pose::from_array(raw.pose),
            position_valid: raw.position_valid,
            orientation_valid: raw.orientation_valid,
            position_tracked: raw.position_tracked,
            orientation_tracked: raw.orientation_tracked,
            sample_time_ns: raw.sample_time_ns,
        }
    }
}

/// A swapchain's id.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct SwapchainId(pub u32);

/// A swapchain of the application's own: images the runtime shows in a layer.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct SwapchainDesc {
    /// A native graphics format value ([`VrSession::swapchain_formats`]).
    pub format: i64,
    pub width: u32,
    pub height: u32,
    pub array_size: u32,
    pub sample_count: u32,
    pub mip_count: u32,
    /// 1 for a flat image, 6 for a cube.
    pub face_count: u32,
    pub color: bool,
    pub sampled: bool,
    pub foveation_density_map: bool,
}

impl SwapchainDesc {
    pub fn new(format: i64, width: u32, height: u32) -> Self {
        Self { format, width, height, array_size: 1, sample_count: 1, mip_count: 1, face_count: 1, color: true, sampled: true, foveation_density_map: false }
    }
}

/// What a layer is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum LayerKind {
    Quad = 0,
    Cylinder = 1,
    Equirect = 2,
    Equirect2 = 3,
    Cube = 4,
}

/// Which eyes see a layer.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum EyeVisibility {
    #[default]
    Both = 0,
    Left = 1,
    Right = 2,
}

/// A layer on top of the headset view, drawn from one of your swapchains.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Layer {
    pub kind: LayerKind,
    /// The space the pose is in.
    pub space: SpaceId,
    pub eyes: EyeVisibility,
    pub swapchain: SwapchainId,
    pub array_index: u32,
    /// The part of the swapchain image shown, `(x, y, width, height)`; a width of 0 means all of it.
    pub region: (i32, i32, u32, u32),
    pub pose: Pose,
    /// Quad: width and height in metres. Equirect: texture scale.
    pub size: [f32; 2],
    /// Equirect: texture bias.
    pub bias: [f32; 2],
    /// Cylinder, equirect and equirect2: metres.
    pub radius: f32,
    /// Cylinder: the angle it spans, radians. Equirect2: the horizontal angle.
    pub central_angle: f32,
    pub aspect_ratio: f32,
    pub upper_vertical_angle: f32,
    pub lower_vertical_angle: f32,
    pub correct_chromatic_aberration: bool,
    pub blend_texture_source_alpha: bool,
    pub unpremultiplied_alpha: bool,
    pub inverted_alpha: bool,
    /// Multiplies and offsets the colour (`XR_KHR_composition_layer_color_scale_bias`): `(scale, bias)`.
    pub color_scale_bias: Option<([f32; 4], [f32; 4])>,
}

impl Layer {
    fn base(kind: LayerKind, space: SpaceId, swapchain: SwapchainId) -> Self {
        Self {
            kind,
            space,
            eyes: EyeVisibility::Both,
            swapchain,
            array_index: 0,
            region: (0, 0, 0, 0),
            pose: Pose::default(),
            size: [1.0, 1.0],
            bias: [0.0, 0.0],
            radius: 1.0,
            central_angle: 1.0,
            aspect_ratio: 1.0,
            upper_vertical_angle: std::f32::consts::FRAC_PI_2,
            lower_vertical_angle: -std::f32::consts::FRAC_PI_2,
            correct_chromatic_aberration: false,
            blend_texture_source_alpha: false,
            unpremultiplied_alpha: false,
            inverted_alpha: false,
            color_scale_bias: None,
        }
    }

    /// A flat rectangle `width` by `height` metres in space.
    pub fn quad(space: SpaceId, swapchain: SwapchainId, pose: Pose, width: f32, height: f32) -> Self {
        Self { pose, size: [width, height], ..Self::base(LayerKind::Quad, space, swapchain) }
    }

    /// Part of a cylinder `radius` metres across, spanning `central_angle` radians.
    pub fn cylinder(space: SpaceId, swapchain: SwapchainId, pose: Pose, radius: f32, central_angle: f32, aspect_ratio: f32) -> Self {
        Self { pose, radius, central_angle, aspect_ratio, ..Self::base(LayerKind::Cylinder, space, swapchain) }
    }

    /// An equirectangular image on a sphere (`radius` 0: infinitely far).
    pub fn equirect(space: SpaceId, swapchain: SwapchainId, pose: Pose, radius: f32) -> Self {
        Self { pose, radius, ..Self::base(LayerKind::Equirect, space, swapchain) }
    }

    /// An equirectangular image given by angles.
    pub fn equirect2(space: SpaceId, swapchain: SwapchainId, pose: Pose, radius: f32, horizontal_angle: f32, upper: f32, lower: f32) -> Self {
        Self { pose, radius, central_angle: horizontal_angle, upper_vertical_angle: upper, lower_vertical_angle: lower, ..Self::base(LayerKind::Equirect2, space, swapchain) }
    }

    /// A cube map (a swapchain with six faces) around the viewer, turned by `orientation`.
    pub fn cube(space: SpaceId, swapchain: SwapchainId, orientation: Quat) -> Self {
        Self { pose: Pose::new(Vec3::ZERO, orientation), ..Self::base(LayerKind::Cube, space, swapchain) }
    }

    fn to_ffi(self) -> ffi::LayerDesc {
        let (scale_bias, scale, bias) = match self.color_scale_bias {
            Some((scale, bias)) => (true, scale, bias),
            None => (false, [1.0; 4], [0.0; 4]),
        };
        ffi::LayerDesc {
            kind: self.kind as u32,
            space: self.space.0,
            eyes: self.eyes as u32,
            swapchain: self.swapchain.0,
            array_index: self.array_index,
            x: self.region.0,
            y: self.region.1,
            width: self.region.2,
            height: self.region.3,
            pose: self.pose.to_array(),
            size: self.size,
            bias: self.bias,
            radius: self.radius,
            central_angle: self.central_angle,
            aspect_ratio: self.aspect_ratio,
            upper_vertical_angle: self.upper_vertical_angle,
            lower_vertical_angle: self.lower_vertical_angle,
            correct_chromatic_aberration: self.correct_chromatic_aberration,
            blend_texture_source_alpha: self.blend_texture_source_alpha,
            unpremultiplied_alpha: self.unpremultiplied_alpha,
            inverted_alpha: self.inverted_alpha,
            use_color_scale_bias: scale_bias,
            color_scale: scale,
            color_bias: bias,
        }
    }
}

/// Which mask mesh.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum VisibilityMaskKind {
    /// What the lens never shows: need not be drawn.
    HiddenTriangles = 0,
    VisibleTriangles = 1,
    LineLoop = 2,
}

/// A visibility mesh in the view's normalised device coordinates.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct VisibilityMask {
    pub vertices: Vec<[f32; 2]>,
    pub indices: Vec<u32>,
}

// ---- render models ---------------------------------------------------------------------------------------------------------------------------

/// A render model's id (this session's).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct RenderModelHandle(pub u32);

/// What the runtime says about a render model.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RenderModelInfo {
    /// How many nodes of the model's glTF the runtime animates.
    pub animatable_nodes: u32,
    /// Names the model's asset for [`VrSession::render_model_asset`].
    pub cache_id: [u8; 16],
}

/// A render model's glTF file and the names of its animatable nodes.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct RenderModelAsset {
    pub gltf: Vec<u8>,
    pub animatable_node_names: Vec<String>,
}

/// One animated node of a render model.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct RenderModelNode {
    pub pose: Pose,
    pub visible: bool,
}

// ---- the accessor -----------------------------------------------------------------------------------------------------------------------------

/// The OpenXR session objects of the engine's VR runtime. Made by `Engine::vr_session()`.
pub struct VrSession<'a> {
    view: Pin<&'a mut EngineView>,
}

impl<'a> VrSession<'a> {
    pub(crate) fn new(view: Pin<&'a mut EngineView>) -> Self {
        Self { view }
    }

    // ---- actions ----

    /// Declares the application's input actions. They are attached when a session is built, so declaring while VR runs rebuilds the session (by itself,
    /// between frames; ids made before stop working). Mistakes change nothing. Works with VR off: the actions are used when a session starts. Declaring
    /// nothing clears them.
    pub fn set_actions(&mut self, sets: &[ActionSet], actions: &[Action], profiles: &[Profile]) -> Result<(), VrError> {
        let sets: Vec<ffi::ActionSetDesc> =
            sets.iter().map(|s| ffi::ActionSetDesc { name: s.name.clone(), localized_name: s.localized_name.clone(), priority: s.priority }).collect();
        let actions: Vec<ffi::ActionDesc> = actions
            .iter()
            .map(|a| ffi::ActionDesc { set: a.set, kind: a.kind as u8, name: a.name.clone(), localized_name: a.localized_name.clone(), subaction_paths: a.subaction_paths.clone() })
            .collect();
        let profiles: Vec<ffi::ProfileDesc> = profiles
            .iter()
            .map(|p| ffi::ProfileDesc {
                path: p.path.clone(),
                required_extension: p.required_extension.clone().unwrap_or_default(),
                bindings: p.bindings.iter().map(|b| ffi::BindingDesc { action: b.action, path: b.path.clone() }).collect(),
                dpads: p
                    .dpad_bindings
                    .iter()
                    .map(|d| ffi::DpadDesc {
                        binding_path: d.binding_path.clone(),
                        set: d.set,
                        force_threshold: d.force_threshold,
                        force_threshold_released: d.force_threshold_released,
                        center_region: d.center_region,
                        wedge_angle: d.wedge_angle,
                        sticky: d.sticky,
                    })
                    .collect(),
            })
            .collect();
        Ok(ffi::vr_set_actions(self.view.as_mut(), &sets, &actions, &profiles)?)
    }

    /// Whether the action (by index) exists in the running session's input, i.e. can be read.
    pub fn action_ready(&mut self, action: u32) -> bool {
        ffi::vr_action_ready(self.view.as_mut(), action)
    }

    /// Which interaction profiles the runtime took (`accepted`) and which it skipped (`skipped`), from the last time actions were attached.
    pub fn action_report(&mut self) -> (Vec<String>, Vec<String>) {
        let text = ffi::vr_action_report(self.view.as_mut());
        let mut accepted = Vec::new();
        let mut skipped = Vec::new();
        for line in text.lines() {
            if let Some(path) = line.strip_prefix("accepted ") {
                accepted.push(path.to_owned());
            } else if let Some(path) = line.strip_prefix("skipped ") {
                skipped.push(path.to_owned());
            }
        }
        (accepted, skipped)
    }

    /// Syncs the action sets now (`&[]`: all of them). The frame loop already does this in `vr_begin_frame`.
    pub fn sync_actions(&mut self, sets: &[u32]) -> Result<(), VrError> {
        Ok(ffi::vr_sync_actions(self.view.as_mut(), sets)?)
    }

    pub fn boolean(&mut self, action: u32, subaction: Option<&str>) -> Result<BooleanState, VrError> {
        let raw = ffi::vr_get_boolean(self.view.as_mut(), action, subaction.unwrap_or(""))?;
        Ok(BooleanState { active: raw.active, value: raw.value, changed: raw.changed })
    }

    pub fn float(&mut self, action: u32, subaction: Option<&str>) -> Result<FloatState, VrError> {
        let raw = ffi::vr_get_float(self.view.as_mut(), action, subaction.unwrap_or(""))?;
        Ok(FloatState { value: raw.value, active: raw.active, changed: raw.changed })
    }

    pub fn vector2(&mut self, action: u32, subaction: Option<&str>) -> Result<Vector2State, VrError> {
        let raw = ffi::vr_get_vector2(self.view.as_mut(), action, subaction.unwrap_or(""))?;
        Ok(Vector2State { value: raw.value, active: raw.active, changed: raw.changed })
    }

    pub fn pose_active(&mut self, action: u32, subaction: Option<&str>) -> Result<bool, VrError> {
        Ok(ffi::vr_pose_active(self.view.as_mut(), action, subaction.unwrap_or(""))?)
    }

    /// Plays a haptic pulse (`amplitude` 0 to 1).
    pub fn vibrate(&mut self, action: u32, subaction: Option<&str>, duration_ns: i64, frequency_hz: f32, amplitude: f32) -> Result<(), VrError> {
        Ok(ffi::vr_vibrate(self.view.as_mut(), action, subaction.unwrap_or(""), duration_ns, frequency_hz, amplitude)?)
    }

    pub fn stop_vibration(&mut self, action: u32, subaction: Option<&str>) -> Result<(), VrError> {
        Ok(ffi::vr_stop_vibration(self.view.as_mut(), action, subaction.unwrap_or(""))?)
    }

    /// The interaction profile bound to a user path (`"/user/hand/left"`); empty when none.
    pub fn current_profile(&mut self, user_path: &str) -> Result<String, VrError> {
        Ok(ffi::vr_current_profile(self.view.as_mut(), user_path)?)
    }

    pub fn vibrate_parametric(&mut self, action: u32, subaction: Option<&str>, effect: &ParametricHaptic) -> Result<(), VrError> {
        let raw = ffi::ParametricDesc {
            amplitude_times: effect.amplitude.iter().map(|p| p.0).collect(),
            amplitude_values: effect.amplitude.iter().map(|p| p.1).collect(),
            frequency_times: effect.frequency.iter().map(|p| p.0).collect(),
            frequency_values: effect.frequency.iter().map(|p| p.1).collect(),
            transient_times: effect.transients.iter().map(|t| t.0).collect(),
            transient_amplitudes: effect.transients.iter().map(|t| t.1).collect(),
            transient_frequencies: effect.transients.iter().map(|t| t.2).collect(),
            min_frequency_hz: effect.min_frequency_hz,
            max_frequency_hz: effect.max_frequency_hz,
            stream_frame: effect.stream_frame as u32,
        };
        Ok(ffi::vr_vibrate_parametric(self.view.as_mut(), action, subaction.unwrap_or(""), &raw)?)
    }

    pub fn parametric_properties(&mut self, action: u32, subaction: Option<&str>) -> Result<ParametricProperties, VrError> {
        let raw = ffi::vr_parametric_properties(self.view.as_mut(), action, subaction.unwrap_or(""))?;
        Ok(ParametricProperties {
            ideal_rate_ns: raw.ideal_rate_ns,
            minimum_first_frame_ns: raw.minimum_first_frame_ns,
            min_frequency_hz: raw.min_frequency_hz,
            max_frequency_hz: raw.max_frequency_hz,
        })
    }

    // ---- the runtime and headset ----

    /// What the runtime and headset are; an error while there is no OpenXR instance.
    pub fn system_info(&mut self) -> Result<SystemInfo, VrError> {
        let raw = ffi::vr_system_info(self.view.as_mut())?;
        Ok(SystemInfo {
            name: raw.name,
            runtime_name: raw.runtime_name,
            runtime_version: raw.runtime_version,
            enabled_extensions: raw.enabled_extensions,
            vendor_id: raw.vendor_id,
            max_swapchain_width: raw.max_swapchain_width,
            max_swapchain_height: raw.max_swapchain_height,
            max_layers: raw.max_layers,
            session_state: SessionState::from_u32(raw.session_state),
            orientation_tracking: raw.orientation_tracking,
            position_tracking: raw.position_tracking,
            eye_gaze_interaction: raw.eye_gaze_interaction,
            user_presence: raw.user_presence,
            foveation_eye_tracked: raw.foveation_eye_tracked,
            hand_tracking: raw.hand_tracking,
            haptic_parametric: raw.haptic_parametric,
        })
    }

    /// The sizes the runtime recommends and allows per view.
    pub fn view_config_views(&mut self) -> Result<Vec<ViewConfigView>, VrError> {
        Ok(ffi::vr_view_config_views(self.view.as_mut())?
            .into_iter()
            .map(|v| ViewConfigView {
                recommended_width: v.recommended_width,
                recommended_height: v.recommended_height,
                recommended_samples: v.recommended_samples,
                max_width: v.max_width,
                max_height: v.max_height,
                max_samples: v.max_samples,
            })
            .collect())
    }

    /// The environment blend modes the headset offers (`XrEnvironmentBlendMode` values: 1 opaque, 2 additive, 3 alpha blend).
    pub fn blend_modes(&mut self) -> Result<Vec<u32>, VrError> {
        Ok(ffi::vr_blend_modes(self.view.as_mut())?)
    }

    /// What the last runtime update reported.
    pub fn last_update(&mut self) -> VrUpdate {
        let raw = ffi::vr_last_update(self.view.as_mut());
        VrUpdate {
            started: raw.started,
            stopped: raw.stopped,
            rebuilt: raw.rebuilt,
            focus_changed: raw.focus_changed,
            user_present_changed: raw.user_present_changed,
            user_present: raw.user_present,
            visibility_mask_changed_views: raw.visibility_mask_changed_views,
            performance_changes: raw.performance_changes.into_iter().map(|c| (c.domain, c.from, c.to)).collect(),
        }
    }

    /// Changes whenever the OpenXR session was rebuilt: ids from an older generation are dead.
    pub fn session_generation(&mut self) -> u32 {
        ffi::vr_session_generation(self.view.as_mut())
    }

    /// Asks the runtime to end the session, as the user leaving VR does.
    pub fn request_exit(&mut self) -> Result<(), VrError> {
        Ok(ffi::vr_request_exit(self.view.as_mut())?)
    }

    // ---- spaces ----

    /// A reference space, its origin moved by `offset`.
    pub fn create_reference_space(&mut self, kind: ReferenceSpaceKind, offset: Pose) -> Result<SpaceId, VrError> {
        Ok(SpaceId(ffi::vr_space_create_reference(self.view.as_mut(), kind as u32, offset.to_array())?))
    }

    /// A space that follows a pose action (a controller's grip or aim).
    pub fn create_action_space(&mut self, action: u32, subaction: Option<&str>, offset: Pose) -> Result<SpaceId, VrError> {
        Ok(SpaceId(ffi::vr_space_create_action(self.view.as_mut(), action, subaction.unwrap_or(""), offset.to_array())?))
    }

    pub fn destroy_space(&mut self, space: SpaceId) -> Result<(), VrError> {
        Ok(ffi::vr_space_destroy(self.view.as_mut(), space.0)?)
    }

    /// Where `space` is in `base` at `time_ns` (a frame's `display_time_ns`). `eye_gaze_sample_time` asks for the time the eyes looked.
    pub fn locate(&mut self, space: SpaceId, base: SpaceId, time_ns: i64, eye_gaze_sample_time: bool) -> Result<SpaceLocation, VrError> {
        Ok(SpaceLocation::from_ffi(ffi::vr_space_locate(self.view.as_mut(), space.0, base.0, time_ns, eye_gaze_sample_time)?))
    }

    /// Locates several spaces at once.
    pub fn locate_many(&mut self, spaces: &[SpaceId], base: SpaceId, time_ns: i64) -> Result<Vec<SpaceLocation>, VrError> {
        let ids: Vec<u32> = spaces.iter().map(|s| s.0).collect();
        Ok(ffi::vr_spaces_locate(self.view.as_mut(), &ids, base.0, time_ns)?.into_iter().map(SpaceLocation::from_ffi).collect())
    }

    /// The eyes' views as seen from `space` at `time_ns`, and whether tracking is good.
    pub fn locate_views(&mut self, space: SpaceId, time_ns: i64) -> Result<(Vec<VrEyeView>, bool), VrError> {
        let raw = ffi::vr_locate_views(self.view.as_mut(), space.0, time_ns)?;
        let views = raw
            .views
            .into_iter()
            .map(|v| VrEyeView {
                position: [v.pose[0], v.pose[1], v.pose[2]],
                orientation: [v.pose[3], v.pose[4], v.pose[5], v.pose[6]],
                angle_left: v.angle_left,
                angle_right: v.angle_right,
                angle_up: v.angle_up,
                angle_down: v.angle_down,
            })
            .collect();
        Ok((views, raw.usable))
    }

    // ---- swapchains and layers ----

    /// The native formats the runtime supports, most preferred first.
    pub fn swapchain_formats(&mut self) -> Result<Vec<i64>, VrError> {
        Ok(ffi::vr_swapchain_formats(self.view.as_mut())?)
    }

    pub fn create_swapchain(&mut self, desc: &SwapchainDesc) -> Result<SwapchainId, VrError> {
        let raw = ffi::SwapchainDescBr {
            format: desc.format,
            width: desc.width,
            height: desc.height,
            array_size: desc.array_size,
            sample_count: desc.sample_count,
            mip_count: desc.mip_count,
            face_count: desc.face_count,
            color: desc.color,
            sampled: desc.sampled,
            foveation_density_map: desc.foveation_density_map,
        };
        Ok(SwapchainId(ffi::vr_swapchain_create(self.view.as_mut(), &raw)?))
    }

    pub fn destroy_swapchain(&mut self, swapchain: SwapchainId) -> Result<(), VrError> {
        Ok(ffi::vr_swapchain_destroy(self.view.as_mut(), swapchain.0)?)
    }

    /// The native image handles (`VkImage` ...) of the swapchain.
    pub fn swapchain_images(&mut self, swapchain: SwapchainId) -> Result<Vec<u64>, VrError> {
        Ok(ffi::vr_swapchain_images(self.view.as_mut(), swapchain.0)?)
    }

    /// The next image to draw into: its index in [`swapchain_images`](Self::swapchain_images). Then [`wait`](Self::swapchain_wait) until the compositor is
    /// done with it, draw, and [`release`](Self::swapchain_release) it before the frame ends.
    pub fn swapchain_acquire(&mut self, swapchain: SwapchainId) -> Result<u32, VrError> {
        Ok(ffi::vr_swapchain_acquire(self.view.as_mut(), swapchain.0)?)
    }

    /// `timeout_ns` negative waits forever.
    pub fn swapchain_wait(&mut self, swapchain: SwapchainId, timeout_ns: i64) -> Result<(), VrError> {
        Ok(ffi::vr_swapchain_wait(self.view.as_mut(), swapchain.0, timeout_ns)?)
    }

    pub fn swapchain_release(&mut self, swapchain: SwapchainId) -> Result<(), VrError> {
        Ok(ffi::vr_swapchain_release(self.view.as_mut(), swapchain.0)?)
    }

    /// Ends the frame begun by `Engine::vr_begin_frame` with `layers` on top of the headset view, in order. A layer naming a space or swapchain that does not
    /// exist is refused. `near_z` and `far_z` are the depth planes the frame was drawn with; `reverse_z` says depth was drawn reverse-Z.
    pub fn end_frame_with_layers(&mut self, near_z: f32, far_z: f32, reverse_z: bool, layers: &[Layer]) -> Result<(), VrError> {
        let raw: Vec<ffi::LayerDesc> = layers.iter().map(|l| l.to_ffi()).collect();
        Ok(ffi::vr_end_frame_layers(self.view.as_mut(), near_z, far_z, reverse_z, &raw)?)
    }

    // ---- masks and render models ----

    /// The hidden-area (or visible-area) mesh of a view, which the lens never shows (`XR_KHR_visibility_mask`).
    pub fn visibility_mask(&mut self, view: u32, kind: VisibilityMaskKind) -> Result<VisibilityMask, VrError> {
        let raw = ffi::vr_visibility_mask(self.view.as_mut(), view, kind as u32)?;
        Ok(VisibilityMask { vertices: raw.vertices.chunks_exact(2).map(|c| [c[0], c[1]]).collect(), indices: raw.indices })
    }

    /// The runtime's interaction render models (`XR_EXT_render_model`): the controller meshes it would draw. Empty when it has none.
    pub fn render_model_ids(&mut self) -> Result<Vec<u64>, VrError> {
        Ok(ffi::vr_render_model_ids(self.view.as_mut())?)
    }

    /// Makes a render model from a runtime id; `gltf_extensions` are the glTF extensions the application can read.
    pub fn create_render_model(&mut self, runtime_id: u64, gltf_extensions: &[&str]) -> Result<RenderModelHandle, VrError> {
        let extensions: Vec<String> = gltf_extensions.iter().map(|e| (*e).to_owned()).collect();
        Ok(RenderModelHandle(ffi::vr_render_model_create(self.view.as_mut(), runtime_id, &extensions)?))
    }

    pub fn destroy_render_model(&mut self, model: RenderModelHandle) -> Result<(), VrError> {
        Ok(ffi::vr_render_model_destroy(self.view.as_mut(), model.0)?)
    }

    pub fn render_model_info(&mut self, model: RenderModelHandle) -> Result<RenderModelInfo, VrError> {
        let raw = ffi::vr_render_model_info(self.view.as_mut(), model.0)?;
        Ok(RenderModelInfo { animatable_nodes: raw.animatable_nodes, cache_id: raw.cache_id })
    }

    /// A model's glTF file and the names of its animatable nodes.
    pub fn render_model_asset(&mut self, cache_id: [u8; 16]) -> Result<RenderModelAsset, VrError> {
        let raw = ffi::vr_render_model_asset(self.view.as_mut(), cache_id)?;
        Ok(RenderModelAsset { gltf: raw.gltf, animatable_node_names: raw.node_names })
    }

    /// The animated nodes' poses at `time_ns`.
    pub fn render_model_nodes(&mut self, model: RenderModelHandle, time_ns: i64) -> Result<Vec<RenderModelNode>, VrError> {
        Ok(ffi::vr_render_model_node_states(self.view.as_mut(), model.0, time_ns)?.into_iter().map(|n| RenderModelNode { pose: Pose::from_array(n.pose), visible: n.visible }).collect())
    }

    /// The user paths (`"/user/hand/left"`) the model stands for.
    pub fn render_model_user_paths(&mut self, model: RenderModelHandle) -> Result<Vec<String>, VrError> {
        Ok(ffi::vr_render_model_user_paths(self.view.as_mut(), model.0)?)
    }

    /// A space that follows the model.
    pub fn render_model_space(&mut self, model: RenderModelHandle) -> Result<SpaceId, VrError> {
        Ok(SpaceId(ffi::vr_render_model_space(self.view.as_mut(), model.0)?))
    }
}
