//! The standalone animation library (`SFT::Animation`): skeletons, clips, poses, skinning, inverse kinematics, retargeting, morph targets and animation
//! graphs, for tools, servers, offline baking and custom renderers. It needs no `Engine`, no window and no GPU.
//!
//! ```
//! use glam::{Quat, Vec3};
//! use sturdy::animation::{Clip, Interpolation, JointTransform, Pose, Property, Skeleton};
//!
//! let rest = Pose::new(vec![JointTransform::default(), JointTransform { translation: Vec3::Y, ..Default::default() }]);
//! let skeleton = Skeleton::new(&[("Root", None), ("Tip", Some(0))], &rest, None)?;
//! let mut clip = Clip::new("Slide", 2)?;
//! clip.set_track(0, Some("Root"), Property::Translation, Interpolation::Linear, &[0.0, 1.0], &[0.0, 0.0, 0.0, 0.0, 0.0, 2.0])?;
//! clip.recompute_duration();
//! let halfway = clip.sample(&skeleton, 0.5, false)?;
//! assert!((halfway.joints[0].translation.z - 1.0).abs() < 1e-4);
//! # Ok::<(), sturdy::animation::AnimationError>(())
//! ```
//!
//! A [`Pose`] is one [`JointTransform`] per joint. Animation graphs are authored as JSON ([`Graph::from_json`]); the code-side builder of the C++ package is
//! not mirrored, since the document says the same thing.

use glam::{Mat4, Quat, Vec3};
use sturdy_sys::animation::ffi;

use cxx::UniquePtr;

/// What went wrong: the reason, in words.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AnimationError(pub String);

impl std::fmt::Display for AnimationError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for AnimationError {}

impl From<cxx::Exception> for AnimationError {
    fn from(e: cxx::Exception) -> Self {
        Self(e.what().to_owned())
    }
}

const STRIDE: usize = 10;

/// One joint's local transform.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct JointTransform {
    pub translation: Vec3,
    pub rotation: Quat,
    pub scale: Vec3,
}

impl Default for JointTransform {
    fn default() -> Self {
        Self { translation: Vec3::ZERO, rotation: Quat::IDENTITY, scale: Vec3::ONE }
    }
}

/// One local transform per joint.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Pose {
    pub joints: Vec<JointTransform>,
}

impl Pose {
    pub fn new(joints: Vec<JointTransform>) -> Self {
        Self { joints }
    }

    /// `joint_count * 10` floats: translation, rotation x y z w, scale.
    pub fn to_floats(&self) -> Vec<f32> {
        let mut out = Vec::with_capacity(self.joints.len() * STRIDE);
        for j in &self.joints {
            out.extend_from_slice(&[j.translation.x, j.translation.y, j.translation.z, j.rotation.x, j.rotation.y, j.rotation.z, j.rotation.w, j.scale.x, j.scale.y, j.scale.z]);
        }
        out
    }

    /// The inverse of [`to_floats`](Self::to_floats); trailing floats that do not make a whole joint are ignored.
    pub fn from_floats(values: &[f32]) -> Self {
        Self {
            joints: values
                .chunks_exact(STRIDE)
                .map(|c| JointTransform { translation: Vec3::new(c[0], c[1], c[2]), rotation: Quat::from_xyzw(c[3], c[4], c[5], c[6]), scale: Vec3::new(c[7], c[8], c[9]) })
                .collect(),
        }
    }
}

fn matrices(values: &[f32]) -> Vec<Mat4> {
    values.chunks_exact(16).map(Mat4::from_cols_slice).collect()
}

/// `out = lerp(a, b, weight)` joint by joint (rotations slerp). The poses must have the same number of joints.
pub fn blend_poses(a: &Pose, b: &Pose, weight: f32) -> Result<Pose, AnimationError> {
    Ok(Pose::from_floats(&ffi::blend_poses(&a.to_floats(), &b.to_floats(), weight)?))
}

/// `base` plus the difference of `additive` from `reference`, by `weight`.
pub fn apply_additive(base: &Pose, additive: &Pose, reference: &Pose, weight: f32) -> Result<Pose, AnimationError> {
    Ok(Pose::from_floats(&ffi::apply_additive(&base.to_floats(), &additive.to_floats(), &reference.to_floats(), weight)?))
}

/// The lower-case, prefix-stripped form of a bone name (`"mixamorig:LeftArm"` becomes `"leftarm"`).
pub fn normalize_joint_name(name: &str) -> String {
    ffi::normalize_joint_name(name)
}

/// A joint hierarchy with a rest pose.
pub struct Skeleton(UniquePtr<ffi::SkeletonObj>);

unsafe impl Send for Skeleton {}
unsafe impl Sync for Skeleton {}

/// A two-joint limb (leg, arm) to bend so its tip reaches a target.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TwoBoneIk {
    /// Thigh or upper arm.
    pub root: u32,
    /// Knee or elbow, a child of `root`.
    pub mid: u32,
    /// Ankle or wrist, a child of `mid`.
    pub tip: u32,
    /// Where the tip should go, in model space.
    pub target: Vec3,
    /// The direction the middle joint should bend toward (model space); `None` keeps the current bend plane.
    pub pole: Option<Vec3>,
    /// 0 leaves the pose alone, 1 is fully solved.
    pub weight: f32,
}

impl Skeleton {
    /// A skeleton from `(name, parent)` per joint (parents before children; `None` for a root), its rest pose, and optionally the inverse bind matrices.
    pub fn new(joints: &[(&str, Option<u32>)], rest_pose: &Pose, inverse_bind: Option<&[Mat4]>) -> Result<Self, AnimationError> {
        let names: Vec<String> = joints.iter().map(|(name, _)| (*name).to_owned()).collect();
        let parents: Vec<u32> = joints.iter().map(|(_, parent)| parent.unwrap_or(u32::MAX)).collect();
        let bind: Vec<f32> = inverse_bind.map(|m| m.iter().flat_map(|m| m.to_cols_array()).collect()).unwrap_or_default();
        Ok(Self(ffi::skeleton_create(&names, &parents, &rest_pose.to_floats(), &bind)?))
    }

    pub fn joint_count(&self) -> u32 {
        ffi::skeleton_joint_count(&self.0)
    }

    /// The joint called `name`.
    pub fn find_joint(&self, name: &str) -> Option<u32> {
        let index = ffi::skeleton_find_joint(&self.0, name);
        (index != u32::MAX).then_some(index)
    }

    pub fn joint_name(&self, index: u32) -> Result<String, AnimationError> {
        Ok(ffi::skeleton_joint_name(&self.0, index)?)
    }

    /// The joint's parent, `None` for a root.
    pub fn joint_parent(&self, index: u32) -> Result<Option<u32>, AnimationError> {
        let parent = ffi::skeleton_joint_parent(&self.0, index)?;
        Ok((parent != u32::MAX).then_some(parent))
    }

    pub fn rest_pose(&self) -> Pose {
        Pose::from_floats(&ffi::skeleton_rest_pose(&self.0))
    }

    /// Each joint's model-space matrix for a local pose.
    pub fn local_to_model(&self, pose: &Pose) -> Result<Vec<Mat4>, AnimationError> {
        Ok(matrices(&ffi::local_to_model(&self.0, &pose.to_floats())?))
    }

    /// Each joint's skinning matrix (model matrix times inverse bind) for a local pose.
    pub fn skin_matrices(&self, pose: &Pose) -> Result<Vec<Mat4>, AnimationError> {
        Ok(matrices(&ffi::skin_matrices(&self.0, &pose.to_floats())?))
    }

    /// Bends a limb so its tip reaches the target; edits `pose`. `Ok(true)` when the target was within reach (an out-of-reach target stretches the limb
    /// straight toward it without lengthening it).
    pub fn solve_two_bone(&self, pose: &mut Pose, ik: &TwoBoneIk) -> Result<bool, AnimationError> {
        let mut floats = pose.to_floats();
        let pole = ik.pole.unwrap_or(Vec3::ZERO);
        let reached = ffi::solve_two_bone(&self.0, &mut floats, ik.root, ik.mid, ik.tip, ik.target.to_array(), pole.to_array(), ik.pole.is_some(), ik.weight)?;
        *pose = Pose::from_floats(&floats);
        Ok(reached)
    }

    /// Turns `joint` so its local `forward_axis` (+Z is the glTF convention) faces `target`, by at most `max_angle_degrees` from the animated direction.
    pub fn solve_look_at(&self, pose: &mut Pose, joint: u32, forward_axis: Vec3, target: Vec3, weight: f32, max_angle_degrees: f32) -> Result<(), AnimationError> {
        let mut floats = pose.to_floats();
        ffi::solve_look_at(&self.0, &mut floats, joint, forward_axis.to_array(), target.to_array(), weight, max_angle_degrees)?;
        *pose = Pose::from_floats(&floats);
        Ok(())
    }

    /// FABRIK for a chain of joints, each the child of the one before; the first stays put. `Ok(true)` when the tip got within `tolerance` of the target.
    pub fn solve_chain(&self, pose: &mut Pose, joints: &[u32], target: Vec3, weight: f32, iterations: u32, tolerance: f32) -> Result<bool, AnimationError> {
        let mut floats = pose.to_floats();
        let reached = ffi::solve_chain(&self.0, &mut floats, joints, target.to_array(), weight, iterations, tolerance)?;
        *pose = Pose::from_floats(&floats);
        Ok(reached)
    }

    /// Guesses which joint plays each humanoid slot, from bone names and hierarchy (Mixamo, Unreal, Biped, VRM, Rigify and plain conventions).
    pub fn guess_humanoid_map(&self) -> HumanoidMap {
        let raw = ffi::guess_humanoid_map(&self.0);
        HumanoidMap { joints: raw.joints, usable: raw.usable }
    }
}

/// The humanoid slots: hips, spine, chest, upper chest, neck, head, then for each side (left first) shoulder, upper arm, lower arm and hand, and for each
/// side upper leg, lower leg, foot and toes. 22 entries, in that order with the left arm before the right arm before the left leg before the right leg.
pub const HUMANOID_BONES: usize = 22;

/// Which joint of a skeleton plays each humanoid slot (`u32::MAX` when the rig has none).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HumanoidMap {
    pub joints: Vec<u32>,
    /// Hips, both legs and both arms are present.
    pub usable: bool,
}

/// Which property of a joint a track animates.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum Property {
    /// Three floats per key.
    Translation = 0,
    /// Four floats per key, x y z w.
    Rotation = 1,
    /// Three floats per key.
    Scale = 2,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum Interpolation {
    Step = 0,
    Linear = 1,
    /// glTF layout: per key an in-tangent, the value and an out-tangent (three times the components).
    CubicSpline = 2,
}

/// An animation clip for a skeleton of a given joint count.
pub struct Clip(UniquePtr<ffi::ClipObj>);

unsafe impl Send for Clip {}
unsafe impl Sync for Clip {}

impl Clip {
    /// An empty clip for a skeleton of `joint_count` joints.
    pub fn new(name: &str, joint_count: u32) -> Result<Self, AnimationError> {
        Ok(Self(ffi::clip_create(name, joint_count)?))
    }

    /// Sets one joint's track for one property: `times` (strictly increasing seconds) and `values` (the property's components per key, times three for cubic
    /// spline). `joint_name` lets the clip be rebound to another skeleton by name.
    pub fn set_track(&mut self, joint_index: u32, joint_name: Option<&str>, property: Property, interpolation: Interpolation, times: &[f32], values: &[f32]) -> Result<(), AnimationError> {
        Ok(ffi::clip_set_track(self.0.pin_mut(), joint_index, joint_name.unwrap_or(""), property as u8, interpolation as u8, times, values)?)
    }

    /// A named event at `time` seconds (a footstep, a muzzle flash).
    pub fn add_event(&mut self, time: f32, name: &str) -> Result<(), AnimationError> {
        Ok(ffi::clip_add_event(self.0.pin_mut(), time, name)?)
    }

    /// Morph-weight keys for the mesh node `target`: `weight_count` floats per key.
    pub fn add_morph_track(&mut self, target: &str, weight_count: u32, interpolation: Interpolation, times: &[f32], values: &[f32]) -> Result<(), AnimationError> {
        Ok(ffi::clip_add_morph_track(self.0.pin_mut(), target, weight_count, interpolation as u8, times, values)?)
    }

    /// Sets the duration to the last key of any track.
    pub fn recompute_duration(&mut self) {
        ffi::clip_recompute_duration(self.0.pin_mut());
    }

    pub fn duration(&self) -> f32 {
        ffi::clip_duration(&self.0)
    }

    pub fn joint_count(&self) -> u32 {
        ffi::clip_joint_count(&self.0)
    }

    pub fn event_count(&self) -> u32 {
        ffi::clip_event_count(&self.0)
    }

    pub fn name(&self) -> String {
        ffi::clip_name(&self.0)
    }

    /// Wraps (`looping`) or clamps a time into the clip.
    pub fn wrap_time(&self, time: f32, looping: bool) -> f32 {
        ffi::clip_wrap_time(&self.0, time, looping)
    }

    /// Every joint at `time`; joints without tracks take the skeleton's rest value.
    pub fn sample(&self, skeleton: &Skeleton, time: f32, looping: bool) -> Result<Pose, AnimationError> {
        Ok(Pose::from_floats(&ffi::clip_sample(&skeleton.0, &self.0, time, looping)?))
    }

    /// The morph weights of the track for `target` (empty for the first track) at `time`.
    pub fn sample_morph(&self, target: &str, time: f32) -> Result<Vec<f32>, AnimationError> {
        Ok(ffi::clip_sample_morph(&self.0, target, time)?)
    }

    /// A copy rebound to `target` purely by joint name; joints the target lacks are dropped, joints the clip lacks keep their rest value.
    pub fn remap_by_name(&self, target: &Skeleton) -> Result<Clip, AnimationError> {
        Ok(Clip(ffi::remap_clip_by_name(&self.0, &target.0)?))
    }

    /// Retargets this clip (authored for `source`) onto `target` through their humanoid maps: each mapped bone keeps its world-space rotation change from rest,
    /// and the hips' travel is scaled by body size. The result is baked at `options.sample_rate`.
    pub fn retarget(&self, source: &Skeleton, source_map: &HumanoidMap, target: &Skeleton, target_map: &HumanoidMap, options: &RetargetOptions) -> Result<Clip, AnimationError> {
        Ok(Clip(ffi::retarget_clip(
            &self.0,
            &source.0,
            &source_map.joints,
            &target.0,
            &target_map.joints,
            options.sample_rate,
            options.hips_translation_scale,
            options.copy_matching_bones,
        )?))
    }

    /// Picks the right strategy for moving this clip from `source` to `target`: a name remap when the rigs share a layout, a humanoid retarget when both
    /// are recognizable humanoids, else a best-effort remap. `sample_rate` of 0 bakes at 30 Hz.
    pub fn adapt(&self, source: &Skeleton, target: &Skeleton, sample_rate: f32) -> Result<Clip, AnimationError> {
        Ok(Clip(ffi::adapt_clip(&self.0, &source.0, &target.0, sample_rate)?))
    }
}

/// How a retarget bakes.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct RetargetOptions {
    /// Baked sampling rate; 0 for 30.
    pub sample_rate: f32,
    /// Scale applied to the hips' movement; negative derives it from the two rigs' hip heights.
    pub hips_translation_scale: f32,
    /// Also copy bones that are not humanoid slots but have the same normalized name in both rigs (fingers, tail, face).
    pub copy_matching_bones: bool,
}

impl Default for RetargetOptions {
    fn default() -> Self {
        Self { sample_rate: 30.0, hips_translation_scale: -1.0, copy_matching_bones: true }
    }
}

/// A skeleton and a clip parsed from a BioVision Hierarchy motion-capture file.
pub struct Bvh {
    pub skeleton: Skeleton,
    pub clip: Clip,
    /// Seconds per frame.
    pub frame_time: f32,
}

impl Bvh {
    /// Parses a BVH document. `scale` multiplies file units to metres (0 picks one from the skeleton's height); `z_up` converts a Z-up file.
    pub fn parse(text: &str, scale: f32, z_up: bool) -> Result<Self, AnimationError> {
        let raw = ffi::load_bvh(text, scale, z_up)?;
        Ok(Self { skeleton: Skeleton(raw.skeleton), clip: Clip(raw.clip), frame_time: raw.frame_time })
    }
}

/// Skinned vertex data, three floats per vertex.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct SkinnedVertices {
    pub positions: Vec<f32>,
    /// Empty when no normals went in.
    pub normals: Vec<f32>,
    /// Empty when no tangents went in.
    pub tangents: Vec<f32>,
}

/// Linear-blend skins vertices: `joints` and `weights` are four per vertex; `positions` three floats per vertex; `normals` and `tangents` three floats per
/// vertex or empty.
pub fn skin_vertices(skin_matrices: &[Mat4], joints: &[u32], weights: &[f32], positions: &[f32], normals: &[f32], tangents: &[f32]) -> Result<SkinnedVertices, AnimationError> {
    let matrices: Vec<f32> = skin_matrices.iter().flat_map(|m| m.to_cols_array()).collect();
    let raw = ffi::skin_vertices(&matrices, joints, weights, positions, normals, tangents)?;
    Ok(SkinnedVertices { positions: raw.positions, normals: raw.normals, tangents: raw.tangents })
}

/// Sparse morph targets (blend shapes) for one mesh.
pub struct MorphSet(UniquePtr<ffi::MorphObj>);

unsafe impl Send for MorphSet {}
unsafe impl Sync for MorphSet {}

impl MorphSet {
    /// Builds the set from dense per-target deltas: each target `vertex_count * 3` position deltas and, when `normal_deltas` is not empty, as many normal
    /// deltas. `default_weights` is empty or one per target.
    pub fn new(vertex_count: u32, names: &[&str], position_deltas: &[f32], normal_deltas: &[f32], default_weights: &[f32]) -> Result<Self, AnimationError> {
        let names: Vec<String> = names.iter().map(|n| (*n).to_owned()).collect();
        Ok(Self(ffi::morph_create(vertex_count, &names, position_deltas, normal_deltas, default_weights)?))
    }

    pub fn vertex_count(&self) -> u32 {
        ffi::morph_vertex_count(&self.0)
    }

    pub fn target_count(&self) -> u32 {
        ffi::morph_target_count(&self.0)
    }

    /// How many (vertex, target) offsets are stored: only what a target actually moves.
    pub fn entry_count(&self) -> u64 {
        ffi::morph_entry_count(&self.0)
    }

    /// One vertex after applying `weights` (one per target).
    pub fn apply(&self, vertex: u32, weights: &[f32], position: Vec3, normal: Vec3) -> Result<(Vec3, Vec3), AnimationError> {
        let raw = ffi::morph_apply(&self.0, vertex, weights, position.to_array(), normal.to_array())?;
        Ok((Vec3::from_array(raw.position), Vec3::from_array(raw.normal)))
    }
}

/// An animation graph: parameters feed clip, blend, additive and state-machine nodes, and layers stack the results. Immutable and shareable; each animated
/// character makes its own [`GraphInstance`].
pub struct Graph(UniquePtr<ffi::GraphObj>);

unsafe impl Send for Graph {}
unsafe impl Sync for Graph {}

impl Graph {
    /// Loads a graph from its JSON document (nodes `clip`, `blend1d`, `blend2d`, `additive`, `mix` and `state_machine`, layers with masks, root motion; see the
    /// C++ `Animation/GraphJson.hpp` for the format). `clips` are looked up by name from the graph's clip nodes; the graph keeps copies.
    pub fn from_json(json: &str, clips: &[&Clip], skeleton: &Skeleton) -> Result<Self, AnimationError> {
        let mut set = ffi::clip_set_new();
        for clip in clips {
            ffi::clip_set_add(set.pin_mut(), &clip.0);
        }
        Ok(Self(ffi::graph_load_json(json, &set, &skeleton.0)?))
    }

    /// A character's running copy of the graph.
    pub fn instance(&self, skeleton: &Skeleton) -> Result<GraphInstance, AnimationError> {
        Ok(GraphInstance(ffi::graph_instance_create(&self.0, &skeleton.0)?))
    }
}

/// An event a graph update fired.
#[derive(Debug, Clone, PartialEq)]
pub struct FiredEvent {
    pub name: String,
    /// The time within the clip that fired it.
    pub clip_time: f32,
}

/// The movement the extracted root made in the last update, in the root joint's parent space.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct RootMotion {
    pub translation: Vec3,
    pub rotation: Quat,
}

/// One character's graph state: its parameters and playback.
pub struct GraphInstance(UniquePtr<ffi::InstanceObj>);

unsafe impl Send for GraphInstance {}

impl GraphInstance {
    /// Parameters are set by name; a name the graph lacks is ignored.
    pub fn set_float(&mut self, name: &str, value: f32) {
        ffi::instance_set_float(self.0.pin_mut(), name, value);
    }

    pub fn set_bool(&mut self, name: &str, value: bool) {
        ffi::instance_set_bool(self.0.pin_mut(), name, value);
    }

    pub fn set_int(&mut self, name: &str, value: i32) {
        ffi::instance_set_int(self.0.pin_mut(), name, value);
    }

    /// Fires a trigger parameter (consumed by the transition that uses it).
    pub fn trigger(&mut self, name: &str) {
        ffi::instance_trigger(self.0.pin_mut(), name);
    }

    pub fn param(&self, name: &str) -> f32 {
        ffi::instance_get_param(&self.0, name)
    }

    /// Advances every active node by `delta_seconds` and returns the final pose.
    pub fn update(&mut self, delta_seconds: f32) -> Result<Pose, AnimationError> {
        Ok(Pose::from_floats(&ffi::instance_update(self.0.pin_mut(), delta_seconds)?))
    }

    /// Events fired by the most recent update.
    pub fn events(&self) -> Vec<FiredEvent> {
        ffi::instance_events(&self.0).into_iter().map(|e| FiredEvent { name: e.name, clip_time: e.clip_time }).collect()
    }

    /// Root motion produced by the most recent update (identity when extraction is off).
    pub fn root_motion(&self) -> RootMotion {
        let raw = ffi::instance_root_motion(&self.0);
        RootMotion { translation: Vec3::from_array(raw.translation), rotation: Quat::from_xyzw(raw.rotation[0], raw.rotation[1], raw.rotation[2], raw.rotation[3]) }
    }

    /// The state the first state machine is in (or fading toward); empty without one.
    pub fn state_name(&self) -> String {
        ffi::instance_state_name(&self.0)
    }

    /// True while a state machine is cross-fading.
    pub fn in_transition(&self) -> bool {
        ffi::instance_in_transition(&self.0)
    }

    /// Restarts every node at its entry state; parameters are kept.
    pub fn reset(&mut self) {
        ffi::instance_reset(self.0.pin_mut());
    }
}
