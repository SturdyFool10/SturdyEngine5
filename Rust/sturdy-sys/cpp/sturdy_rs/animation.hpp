// Rust <-> SturdyEngine 5 shim for the standalone animation library. See src/animation.rs.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <rust/cxx.h>

#include <Animation/Clip.hpp>
#include <Animation/Graph.hpp>
#include <Animation/Morph.hpp>
#include <Animation/Skeleton.hpp>

namespace sturdy_rs::animation {

    struct HumanoidGuess;
    struct SkinnedVertices;
    struct MorphedVertex;
    struct AnimEventDesc;
    struct RootMotionDesc;
    struct BvhResult;

    struct SkeletonObj {
        std::shared_ptr<SFT::Animation::Skeleton> skeleton;
    };
    struct ClipObj {
        SFT::Animation::Clip clip;
    };
    struct ClipSet {
        std::vector<std::shared_ptr<const SFT::Animation::Clip>> clips;
    };
    struct MorphObj {
        SFT::Animation::MorphTargetSet set;
    };
    struct GraphObj {
        std::shared_ptr<const SFT::Animation::GraphDef> def;
    };
    struct InstanceObj {
        std::shared_ptr<const SFT::Animation::GraphDef> def;
        std::shared_ptr<SFT::Animation::Skeleton> skeleton;
        std::unique_ptr<SFT::Animation::GraphInstance> instance;
    };

    std::unique_ptr<SkeletonObj> skeleton_create(const rust::Vec<rust::String> &names, rust::Slice<const std::uint32_t> parents, rust::Slice<const float> rest_pose,
                                                 rust::Slice<const float> inverse_bind);
    std::uint32_t skeleton_joint_count(const SkeletonObj &skeleton);
    std::uint32_t skeleton_find_joint(const SkeletonObj &skeleton, rust::Str name);
    rust::String skeleton_joint_name(const SkeletonObj &skeleton, std::uint32_t index);
    std::uint32_t skeleton_joint_parent(const SkeletonObj &skeleton, std::uint32_t index);
    rust::Vec<float> skeleton_rest_pose(const SkeletonObj &skeleton);
    rust::Vec<float> local_to_model(const SkeletonObj &skeleton, rust::Slice<const float> pose);
    rust::Vec<float> skin_matrices(const SkeletonObj &skeleton, rust::Slice<const float> pose);
    rust::Vec<float> blend_poses(rust::Slice<const float> a, rust::Slice<const float> b, float weight);
    rust::Vec<float> apply_additive(rust::Slice<const float> base, rust::Slice<const float> additive, rust::Slice<const float> reference, float weight);

    std::unique_ptr<ClipObj> clip_create(rust::Str name, std::uint32_t joint_count);
    void clip_set_track(ClipObj &clip, std::uint32_t joint_index, rust::Str joint_name, std::uint8_t property, std::uint8_t interpolation, rust::Slice<const float> times,
                        rust::Slice<const float> values);
    void clip_add_event(ClipObj &clip, float time, rust::Str name);
    void clip_add_morph_track(ClipObj &clip, rust::Str target, std::uint32_t weight_count, std::uint8_t interpolation, rust::Slice<const float> times,
                              rust::Slice<const float> values);
    void clip_recompute_duration(ClipObj &clip);
    float clip_duration(const ClipObj &clip);
    std::uint32_t clip_joint_count(const ClipObj &clip);
    std::uint32_t clip_event_count(const ClipObj &clip);
    rust::String clip_name(const ClipObj &clip);
    float clip_wrap_time(const ClipObj &clip, float time, bool looping);
    rust::Vec<float> clip_sample(const SkeletonObj &skeleton, const ClipObj &clip, float time, bool looping);
    rust::Vec<float> clip_sample_morph(const ClipObj &clip, rust::Str target, float time);

    BvhResult load_bvh(rust::Str text, float scale, bool z_up);

    bool solve_two_bone(const SkeletonObj &skeleton, rust::Slice<float> pose, std::uint32_t root, std::uint32_t mid, std::uint32_t tip, std::array<float, 3> target,
                        std::array<float, 3> pole, bool has_pole, float weight);
    void solve_look_at(const SkeletonObj &skeleton, rust::Slice<float> pose, std::uint32_t joint, std::array<float, 3> forward_axis, std::array<float, 3> target, float weight,
                       float max_angle_degrees);
    bool solve_chain(const SkeletonObj &skeleton, rust::Slice<float> pose, rust::Slice<const std::uint32_t> joints, std::array<float, 3> target, float weight,
                     std::uint32_t iterations, float tolerance);

    HumanoidGuess guess_humanoid_map(const SkeletonObj &skeleton);
    rust::String normalize_joint_name(rust::Str name);
    std::unique_ptr<ClipObj> remap_clip_by_name(const ClipObj &clip, const SkeletonObj &target);
    std::unique_ptr<ClipObj> retarget_clip(const ClipObj &clip, const SkeletonObj &source, rust::Slice<const std::uint32_t> source_map, const SkeletonObj &target,
                                           rust::Slice<const std::uint32_t> target_map, float sample_rate, float hips_translation_scale, bool copy_matching_bones);
    std::unique_ptr<ClipObj> adapt_clip(const ClipObj &clip, const SkeletonObj &source, const SkeletonObj &target, float sample_rate);

    SkinnedVertices skin_vertices(rust::Slice<const float> skin_matrices, rust::Slice<const std::uint32_t> joints, rust::Slice<const float> weights,
                                  rust::Slice<const float> positions, rust::Slice<const float> normals, rust::Slice<const float> tangents);

    std::unique_ptr<MorphObj> morph_create(std::uint32_t vertex_count, const rust::Vec<rust::String> &names, rust::Slice<const float> position_deltas,
                                           rust::Slice<const float> normal_deltas, rust::Slice<const float> default_weights);
    std::uint32_t morph_vertex_count(const MorphObj &set);
    std::uint32_t morph_target_count(const MorphObj &set);
    std::uint64_t morph_entry_count(const MorphObj &set);
    MorphedVertex morph_apply(const MorphObj &set, std::uint32_t vertex, rust::Slice<const float> weights, std::array<float, 3> position, std::array<float, 3> normal);

    std::unique_ptr<ClipSet> clip_set_new();
    void clip_set_add(ClipSet &set, const ClipObj &clip);
    std::unique_ptr<GraphObj> graph_load_json(rust::Str json, const ClipSet &clips, const SkeletonObj &skeleton);
    std::unique_ptr<InstanceObj> graph_instance_create(const GraphObj &graph, const SkeletonObj &skeleton);
    void instance_set_float(InstanceObj &instance, rust::Str name, float value);
    void instance_set_bool(InstanceObj &instance, rust::Str name, bool value);
    void instance_set_int(InstanceObj &instance, rust::Str name, std::int32_t value);
    void instance_trigger(InstanceObj &instance, rust::Str name);
    float instance_get_param(const InstanceObj &instance, rust::Str name);
    rust::Vec<float> instance_update(InstanceObj &instance, float delta_seconds);
    rust::Vec<AnimEventDesc> instance_events(const InstanceObj &instance);
    RootMotionDesc instance_root_motion(const InstanceObj &instance);
    rust::String instance_state_name(const InstanceObj &instance);
    bool instance_in_transition(const InstanceObj &instance);
    void instance_reset(InstanceObj &instance);

} // namespace sturdy_rs::animation
