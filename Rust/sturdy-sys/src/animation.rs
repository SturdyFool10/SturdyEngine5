//! Raw `cxx` bindings for the standalone animation library (`SFT::Animation`): skeletons, clips, poses, skinning, inverse kinematics, retargeting, morph
//! targets and animation graphs. Nothing here needs an engine.
//!
//! A pose crosses as `joint_count * 10` floats (translation, rotation x y z w, scale); matrices as 16 floats each, column-major. The objects are opaque C++
//! values; what C++ reports as an exception comes back as `Err`.

#[cxx::bridge(namespace = "sturdy_rs::animation")]
pub mod ffi {
    #[derive(Debug, Clone, Default)]
    struct HumanoidGuess {
        /// 22 joint indices, `u32::MAX` for a slot the rig lacks.
        joints: Vec<u32>,
        /// Hips, both legs and both arms are present.
        usable: bool,
    }

    #[derive(Debug, Clone, Default)]
    struct SkinnedVertices {
        positions: Vec<f32>,
        normals: Vec<f32>,
        tangents: Vec<f32>,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct MorphedVertex {
        position: [f32; 3],
        normal: [f32; 3],
    }

    #[derive(Debug, Clone, Default)]
    struct AnimEventDesc {
        name: String,
        clip_time: f32,
    }

    #[derive(Debug, Clone, Copy, Default)]
    struct RootMotionDesc {
        translation: [f32; 3],
        /// x y z w.
        rotation: [f32; 4],
    }

    struct BvhResult {
        skeleton: UniquePtr<SkeletonObj>,
        clip: UniquePtr<ClipObj>,
        frame_time: f32,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/animation.hpp");

        type SkeletonObj;
        type ClipObj;
        type ClipSet;
        type MorphObj;
        type GraphObj;
        type InstanceObj;

        fn skeleton_create(names: &Vec<String>, parents: &[u32], rest_pose: &[f32], inverse_bind: &[f32]) -> Result<UniquePtr<SkeletonObj>>;
        fn skeleton_joint_count(skeleton: &SkeletonObj) -> u32;
        /// `u32::MAX` when there is no such joint.
        fn skeleton_find_joint(skeleton: &SkeletonObj, name: &str) -> u32;
        fn skeleton_joint_name(skeleton: &SkeletonObj, index: u32) -> Result<String>;
        fn skeleton_joint_parent(skeleton: &SkeletonObj, index: u32) -> Result<u32>;
        fn skeleton_rest_pose(skeleton: &SkeletonObj) -> Vec<f32>;
        fn local_to_model(skeleton: &SkeletonObj, pose: &[f32]) -> Result<Vec<f32>>;
        fn skin_matrices(skeleton: &SkeletonObj, pose: &[f32]) -> Result<Vec<f32>>;
        fn blend_poses(a: &[f32], b: &[f32], weight: f32) -> Result<Vec<f32>>;
        fn apply_additive(base: &[f32], additive: &[f32], reference: &[f32], weight: f32) -> Result<Vec<f32>>;

        fn clip_create(name: &str, joint_count: u32) -> Result<UniquePtr<ClipObj>>;
        /// `property`: 0 translation, 1 rotation, 2 scale; `interpolation`: 0 step, 1 linear, 2 cubic spline.
        #[allow(clippy::too_many_arguments)]
        fn clip_set_track(clip: Pin<&mut ClipObj>, joint_index: u32, joint_name: &str, property: u8, interpolation: u8, times: &[f32], values: &[f32]) -> Result<()>;
        fn clip_add_event(clip: Pin<&mut ClipObj>, time: f32, name: &str) -> Result<()>;
        fn clip_add_morph_track(clip: Pin<&mut ClipObj>, target: &str, weight_count: u32, interpolation: u8, times: &[f32], values: &[f32]) -> Result<()>;
        fn clip_recompute_duration(clip: Pin<&mut ClipObj>);
        fn clip_duration(clip: &ClipObj) -> f32;
        fn clip_joint_count(clip: &ClipObj) -> u32;
        fn clip_event_count(clip: &ClipObj) -> u32;
        fn clip_name(clip: &ClipObj) -> String;
        fn clip_wrap_time(clip: &ClipObj, time: f32, looping: bool) -> f32;
        fn clip_sample(skeleton: &SkeletonObj, clip: &ClipObj, time: f32, looping: bool) -> Result<Vec<f32>>;
        fn clip_sample_morph(clip: &ClipObj, target: &str, time: f32) -> Result<Vec<f32>>;

        fn load_bvh(text: &str, scale: f32, z_up: bool) -> Result<BvhResult>;

        fn solve_two_bone(skeleton: &SkeletonObj, pose: &mut [f32], root: u32, mid: u32, tip: u32, target: [f32; 3], pole: [f32; 3], has_pole: bool, weight: f32) -> Result<bool>;
        fn solve_look_at(skeleton: &SkeletonObj, pose: &mut [f32], joint: u32, forward_axis: [f32; 3], target: [f32; 3], weight: f32, max_angle_degrees: f32) -> Result<()>;
        fn solve_chain(skeleton: &SkeletonObj, pose: &mut [f32], joints: &[u32], target: [f32; 3], weight: f32, iterations: u32, tolerance: f32) -> Result<bool>;

        fn guess_humanoid_map(skeleton: &SkeletonObj) -> HumanoidGuess;
        fn normalize_joint_name(name: &str) -> String;
        fn remap_clip_by_name(clip: &ClipObj, target: &SkeletonObj) -> Result<UniquePtr<ClipObj>>;
        #[allow(clippy::too_many_arguments)]
        fn retarget_clip(
            clip: &ClipObj,
            source: &SkeletonObj,
            source_map: &[u32],
            target: &SkeletonObj,
            target_map: &[u32],
            sample_rate: f32,
            hips_translation_scale: f32,
            copy_matching_bones: bool,
        ) -> Result<UniquePtr<ClipObj>>;
        fn adapt_clip(clip: &ClipObj, source: &SkeletonObj, target: &SkeletonObj, sample_rate: f32) -> Result<UniquePtr<ClipObj>>;

        /// `normals` and `tangents` may be empty.
        fn skin_vertices(skin_matrices: &[f32], joints: &[u32], weights: &[f32], positions: &[f32], normals: &[f32], tangents: &[f32]) -> Result<SkinnedVertices>;

        fn morph_create(vertex_count: u32, names: &Vec<String>, position_deltas: &[f32], normal_deltas: &[f32], default_weights: &[f32]) -> Result<UniquePtr<MorphObj>>;
        fn morph_vertex_count(set: &MorphObj) -> u32;
        fn morph_target_count(set: &MorphObj) -> u32;
        fn morph_entry_count(set: &MorphObj) -> u64;
        fn morph_apply(set: &MorphObj, vertex: u32, weights: &[f32], position: [f32; 3], normal: [f32; 3]) -> Result<MorphedVertex>;

        fn clip_set_new() -> UniquePtr<ClipSet>;
        /// The graph works from a copy, so editing the clip later changes nothing.
        fn clip_set_add(set: Pin<&mut ClipSet>, clip: &ClipObj);
        fn graph_load_json(json: &str, clips: &ClipSet, skeleton: &SkeletonObj) -> Result<UniquePtr<GraphObj>>;
        fn graph_instance_create(graph: &GraphObj, skeleton: &SkeletonObj) -> Result<UniquePtr<InstanceObj>>;
        fn instance_set_float(instance: Pin<&mut InstanceObj>, name: &str, value: f32);
        fn instance_set_bool(instance: Pin<&mut InstanceObj>, name: &str, value: bool);
        fn instance_set_int(instance: Pin<&mut InstanceObj>, name: &str, value: i32);
        fn instance_trigger(instance: Pin<&mut InstanceObj>, name: &str);
        fn instance_get_param(instance: &InstanceObj, name: &str) -> f32;
        fn instance_update(instance: Pin<&mut InstanceObj>, delta_seconds: f32) -> Result<Vec<f32>>;
        fn instance_events(instance: &InstanceObj) -> Vec<AnimEventDesc>;
        fn instance_root_motion(instance: &InstanceObj) -> RootMotionDesc;
        fn instance_state_name(instance: &InstanceObj) -> String;
        fn instance_in_transition(instance: &InstanceObj) -> bool;
        fn instance_reset(instance: Pin<&mut InstanceObj>);
    }
}
