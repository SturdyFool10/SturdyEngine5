/// C ABI for the standalone animation library (`Animation/`): skeletons, clips, poses, skinning, inverse kinematics, retargeting, morph targets and graphs, with no
/// engine behind them. Thin: the work lives in the Animation package; this file owns handles, checks sizes and finite numbers, and converts flat float arrays.
///
/// A pose is `joint_count * 10` floats (translation, rotation x y z w, scale); matrices are 16 floats column-major.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <Animation/Bvh.hpp>
#include <Animation/Clip.hpp>
#include <Animation/Graph.hpp>
#include <Animation/GraphJson.hpp>
#include <Animation/Ik.hpp>
#include <Animation/Morph.hpp>
#include <Animation/Retarget.hpp>
#include <Animation/Skeleton.hpp>
#include <Animation/Skin.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace An = SFT::Animation;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;
    using SFT::u64;

    constexpr uint32_t stride = STURDY_ANIM_POSE_STRIDE;
    constexpr uint32_t max_joints = 65536;

    /// Owns the objects behind one kind of owned handle. Tokens are never reused, so a released handle can only resolve to "expired".
    template <class T, HandleKind Kind>
    class Owned {
      public:
        [[nodiscard]] u64 add(std::unique_ptr<T> object) {
            const std::lock_guard lock{mutex_};
            const u64 token = mint_handle(Kind, object.get());
            items_.emplace(token, std::move(object));
            return token;
        }
        [[nodiscard]] SturdyResult get(u64 token, T **out) const noexcept {
            void *pointer = nullptr;
            const SturdyResult result = resolve_handle(token, Kind, &pointer);
            if (result == STURDY_OK) {
                *out = static_cast<T *>(pointer);
            }
            return result;
        }
        [[nodiscard]] SturdyResult release(u64 token) {
            T *object = nullptr;
            if (const SturdyResult result = get(token, &object); result != STURDY_OK) {
                return result;
            }
            revoke_handle(token);
            std::unique_ptr<T> doomed;
            {
                const std::lock_guard lock{mutex_};
                if (const auto it = items_.find(token); it != items_.end()) {
                    doomed = std::move(it->second);
                    items_.erase(it);
                }
            }
            return STURDY_OK;
        }

      private:
        mutable std::mutex mutex_;
        std::map<u64, std::unique_ptr<T>> items_;
    };

    struct SkeletonBox { std::shared_ptr<An::Skeleton> skeleton; };
    struct ClipBox { std::shared_ptr<An::Clip> clip; };
    struct MorphBox { An::MorphTargetSet set; };
    struct GraphBox { std::shared_ptr<const An::GraphDef> def; };
    struct InstanceBox {
        std::shared_ptr<const An::GraphDef> def;
        std::shared_ptr<An::Skeleton> skeleton;
        std::unique_ptr<An::GraphInstance> instance;
    };

    Owned<SkeletonBox, HandleKind::AnimSkeleton> g_skeletons;
    Owned<ClipBox, HandleKind::AnimClip> g_clips;
    Owned<MorphBox, HandleKind::AnimMorphSet> g_morphs;
    Owned<GraphBox, HandleKind::AnimGraph> g_graphs;
    Owned<InstanceBox, HandleKind::AnimGraphInstance> g_instances;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    [[nodiscard]] bool finite_all(const float *values, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (!std::isfinite(values[i])) return false;
        }
        return true;
    }

    [[nodiscard]] glm::vec3 vec3_of(const float *v) noexcept { return {v[0], v[1], v[2]}; }

    [[nodiscard]] An::Pose to_pose(const float *values, uint32_t joints) {
        An::Pose pose(joints);
        for (uint32_t j = 0; j < joints; ++j) {
            const float *p = values + static_cast<std::size_t>(j) * stride;
            pose[j].translation = {p[0], p[1], p[2]};
            pose[j].rotation = glm::normalize(glm::quat(p[6], p[3], p[4], p[5]));
            pose[j].scale = {p[7], p[8], p[9]};
        }
        return pose;
    }

    void from_pose(const An::Pose &pose, float *out) noexcept {
        for (std::size_t j = 0; j < pose.size(); ++j) {
            float *p = out + j * stride;
            p[0] = pose[j].translation.x;
            p[1] = pose[j].translation.y;
            p[2] = pose[j].translation.z;
            p[3] = pose[j].rotation.x;
            p[4] = pose[j].rotation.y;
            p[5] = pose[j].rotation.z;
            p[6] = pose[j].rotation.w;
            p[7] = pose[j].scale.x;
            p[8] = pose[j].scale.y;
            p[9] = pose[j].scale.z;
        }
    }

    /// A pose input must hold finite numbers and a rotation that can be normalised.
    [[nodiscard]] bool pose_ok(const float *values, uint32_t joints) noexcept {
        if (!finite_all(values, static_cast<std::size_t>(joints) * stride)) return false;
        for (uint32_t j = 0; j < joints; ++j) {
            const float *q = values + static_cast<std::size_t>(j) * stride + 3;
            if (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] < 1e-12f) return false;
        }
        return true;
    }

    [[nodiscard]] std::uint32_t joints_of(const SkeletonBox &box) noexcept { return static_cast<std::uint32_t>(box.skeleton->joint_count()); }

    [[nodiscard]] SturdyResult string_out(const std::string &text, char *buffer, uint64_t capacity, uint64_t *out_length) noexcept {
        SFT::usize length = 0;
        const SturdyResult result = copy_string_out(text, buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) *out_length = length;
        return result;
    }

    [[nodiscard]] An::Track make_track(SturdyAnimInterpolation interpolation, uint32_t key_count, const float *times, const float *values, uint64_t value_count,
                                       uint32_t components, const char **error) {
        An::Track track;
        if (static_cast<uint32_t>(interpolation) > static_cast<uint32_t>(STURDY_ANIM_INTERPOLATION_CUBIC_SPLINE)) {
            *error = "unknown interpolation";
            return track;
        }
        if (key_count == 0 || times == nullptr || values == nullptr) {
            *error = "a track needs at least one key, and times and values";
            return track;
        }
        const uint64_t per_key = static_cast<uint64_t>(components) * (interpolation == STURDY_ANIM_INTERPOLATION_CUBIC_SPLINE ? 3 : 1);
        if (value_count != per_key * key_count) {
            *error = "value_count does not match the key count and the property's components";
            return track;
        }
        if (!finite_all(times, key_count) || !finite_all(values, value_count)) {
            *error = "times and values must be finite";
            return track;
        }
        for (uint32_t i = 1; i < key_count; ++i) {
            if (!(times[i] > times[i - 1])) {
                *error = "key times must be strictly increasing";
                return track;
            }
        }
        track.interpolation = static_cast<An::Interpolation>(interpolation);
        track.times.assign(times, times + key_count);
        track.values.assign(values, values + value_count);
        return track;
    }

    [[nodiscard]] SturdyResult new_clip(An::Clip clip, SturdyAnimClip *out) {
        out->token = g_clips.add(std::make_unique<ClipBox>(ClipBox{std::make_shared<An::Clip>(std::move(clip))}));
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult new_skeleton(An::Skeleton skeleton, SturdyAnimSkeleton *out) {
        out->token = g_skeletons.add(std::make_unique<SkeletonBox>(SkeletonBox{std::make_shared<An::Skeleton>(std::move(skeleton))}));
        return STURDY_OK;
    }

    [[nodiscard]] An::HumanoidMap map_of(const uint32_t *joints) {
        An::HumanoidMap map;
        for (std::size_t i = 0; i < An::humanoid_bone_count; ++i) map.joints[i] = joints[i];
        return map;
    }

    [[nodiscard]] bool map_ok(const uint32_t *joints, uint32_t joint_count) noexcept {
        for (std::size_t i = 0; i < An::humanoid_bone_count; ++i) {
            if (joints[i] != An::no_joint && joints[i] >= joint_count) return false;
        }
        return true;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_create(uint32_t joint_count, const char *const *names, const uint32_t *parents, const float *rest_pose,
                                                         const float *inverse_bind, SturdyAnimSkeleton *out_skeleton) {
    return guarded([&]() -> SturdyResult {
        if (out_skeleton == nullptr || names == nullptr || parents == nullptr || rest_pose == nullptr) return invalid("names, parents, rest_pose and out_skeleton must not be null");
        if (joint_count == 0 || joint_count > max_joints) return invalid("joint_count must be 1 to 65536");
        if (!pose_ok(rest_pose, joint_count)) return invalid("the rest pose must be finite with non-zero rotations");
        if (inverse_bind != nullptr && !finite_all(inverse_bind, static_cast<std::size_t>(joint_count) * 16)) return invalid("inverse_bind must be finite");
        An::Skeleton skeleton;
        skeleton.parents.assign(parents, parents + joint_count);
        for (uint32_t i = 0; i < joint_count; ++i) {
            if (names[i] == nullptr) return invalid("a joint name is null");
            skeleton.names.push_back(SFT::UString::from_c_str(names[i]));
        }
        skeleton.rest_pose = to_pose(rest_pose, joint_count);
        skeleton.inverse_bind.assign(joint_count, glm::mat4(1.0f));
        if (inverse_bind != nullptr) std::memcpy(skeleton.inverse_bind.data(), inverse_bind, sizeof(glm::mat4) * joint_count);
        if (!skeleton.valid()) return invalid("the skeleton is not valid (parents must come before their children)");
        return new_skeleton(std::move(skeleton), out_skeleton);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_release(SturdyAnimSkeleton skeleton) {
    return guarded([&]() -> SturdyResult { return g_skeletons.release(skeleton.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_joint_count(SturdyAnimSkeleton skeleton, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) return invalid("out_count must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        *out_count = joints_of(*box);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_find_joint(SturdyAnimSkeleton skeleton, const char *name, uint32_t *out_index) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_index == nullptr) return invalid("name and out_index must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        *out_index = box->skeleton->find_joint(SFT::ustr{name});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_joint_name(SturdyAnimSkeleton skeleton, uint32_t index, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        if (index >= box->skeleton->names.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "joint index out of range");
        return string_out(box->skeleton->names[index].cpp_string(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_joint_parent(SturdyAnimSkeleton skeleton, uint32_t index, uint32_t *out_parent) {
    return guarded([&]() -> SturdyResult {
        if (out_parent == nullptr) return invalid("out_parent must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        if (index >= box->skeleton->parents.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "joint index out of range");
        *out_parent = box->skeleton->parents[index];
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skeleton_rest_pose(SturdyAnimSkeleton skeleton, float *out_pose, uint64_t float_capacity) {
    return guarded([&]() -> SturdyResult {
        if (out_pose == nullptr) return invalid("out_pose must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        if (float_capacity < static_cast<uint64_t>(joints_of(*box)) * stride) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_pose is too small");
        from_pose(An::rest_pose_of(*box->skeleton), out_pose);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_local_to_model(SturdyAnimSkeleton skeleton, const float *pose, float *out_matrices, uint64_t float_capacity) {
    return guarded([&]() -> SturdyResult {
        if (pose == nullptr || out_matrices == nullptr) return invalid("pose and out_matrices must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        const uint32_t n = joints_of(*box);
        if (!pose_ok(pose, n)) return invalid("the pose must be finite with non-zero rotations");
        if (float_capacity < static_cast<uint64_t>(n) * 16) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_matrices is too small");
        std::vector<glm::mat4> model;
        An::local_to_model(*box->skeleton, to_pose(pose, n), model);
        std::memcpy(out_matrices, model.data(), sizeof(glm::mat4) * n);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skin_matrices(SturdyAnimSkeleton skeleton, const float *pose, float *out_matrices, uint64_t float_capacity) {
    return guarded([&]() -> SturdyResult {
        if (pose == nullptr || out_matrices == nullptr) return invalid("pose and out_matrices must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        const uint32_t n = joints_of(*box);
        if (!pose_ok(pose, n)) return invalid("the pose must be finite with non-zero rotations");
        if (float_capacity < static_cast<uint64_t>(n) * 16) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_matrices is too small");
        std::vector<glm::mat4> skin;
        An::skin_matrices(*box->skeleton, to_pose(pose, n), skin);
        std::memcpy(out_matrices, skin.data(), sizeof(glm::mat4) * n);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_blend_poses(uint32_t joint_count, const float *a, const float *b, float weight, float *out) {
    return guarded([&]() -> SturdyResult {
        if (a == nullptr || b == nullptr || out == nullptr || joint_count == 0 || joint_count > max_joints) return invalid("poses must not be null and joint_count must be 1 to 65536");
        if (!std::isfinite(weight) || !pose_ok(a, joint_count) || !pose_ok(b, joint_count)) return invalid("poses and weight must be finite");
        An::Pose result;
        An::blend_poses(to_pose(a, joint_count), to_pose(b, joint_count), weight, result);
        from_pose(result, out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_apply_additive(uint32_t joint_count, const float *base, const float *additive, const float *reference, float weight, float *out) {
    return guarded([&]() -> SturdyResult {
        if (base == nullptr || additive == nullptr || reference == nullptr || out == nullptr || joint_count == 0 || joint_count > max_joints) {
            return invalid("poses must not be null and joint_count must be 1 to 65536");
        }
        if (!std::isfinite(weight) || !pose_ok(base, joint_count) || !pose_ok(additive, joint_count) || !pose_ok(reference, joint_count)) return invalid("poses and weight must be finite");
        An::Pose result;
        An::apply_additive(to_pose(base, joint_count), to_pose(additive, joint_count), to_pose(reference, joint_count), weight, result);
        from_pose(result, out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_create(const char *name, uint32_t joint_count, SturdyAnimClip *out_clip) {
    return guarded([&]() -> SturdyResult {
        if (out_clip == nullptr) return invalid("out_clip must not be null");
        if (joint_count == 0 || joint_count > max_joints) return invalid("joint_count must be 1 to 65536");
        An::Clip clip;
        clip.name = SFT::UString::from_c_str(name != nullptr ? name : "");
        clip.channels.resize(joint_count);
        clip.joint_names.resize(joint_count);
        return new_clip(std::move(clip), out_clip);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_release(SturdyAnimClip clip) {
    return guarded([&]() -> SturdyResult { return g_clips.release(clip.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_set_track(SturdyAnimClip clip, uint32_t joint_index, const char *joint_name, SturdyAnimProperty property,
                                                        SturdyAnimInterpolation interpolation, uint32_t key_count, const float *times, const float *values,
                                                        uint64_t value_count) {
    return guarded([&]() -> SturdyResult {
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        if (joint_index >= box->clip->channels.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "joint index out of range");
        if (static_cast<uint32_t>(property) > static_cast<uint32_t>(STURDY_ANIM_PROPERTY_SCALE)) return invalid("unknown property");
        const char *error = nullptr;
        An::Track track = make_track(interpolation, key_count, times, values, value_count, property == STURDY_ANIM_PROPERTY_ROTATION ? 4 : 3, &error);
        if (error != nullptr) return invalid(error);
        An::JointChannels &channels = box->clip->channels[joint_index];
        (property == STURDY_ANIM_PROPERTY_TRANSLATION ? channels.translation : property == STURDY_ANIM_PROPERTY_ROTATION ? channels.rotation : channels.scale) = std::move(track);
        if (joint_name != nullptr) box->clip->joint_names[joint_index] = SFT::UString::from_c_str(joint_name);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_add_event(SturdyAnimClip clip, float time, const char *name) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || !std::isfinite(time) || time < 0.0f) return invalid("name must not be null and time must be finite and not negative");
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        box->clip->events.push_back(An::ClipEvent{time, SFT::UString::from_c_str(name)});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_add_morph_track(SturdyAnimClip clip, const char *target, uint32_t weight_count, SturdyAnimInterpolation interpolation,
                                                              uint32_t key_count, const float *times, const float *values, uint64_t value_count) {
    return guarded([&]() -> SturdyResult {
        if (target == nullptr || weight_count == 0 || weight_count > 4096) return invalid("target must not be null and weight_count must be 1 to 4096");
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        const char *error = nullptr;
        An::Track track = make_track(interpolation, key_count, times, values, value_count, weight_count, &error);
        if (error != nullptr) return invalid(error);
        An::MorphTrack morph;
        morph.target = SFT::UString::from_c_str(target);
        morph.weight_count = weight_count;
        morph.track = std::move(track);
        box->clip->morph_tracks.push_back(std::move(morph));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_recompute_duration(SturdyAnimClip clip) {
    return guarded([&]() -> SturdyResult {
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        box->clip->recompute_duration();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_info(SturdyAnimClip clip, float *out_duration, uint32_t *out_joint_count, uint32_t *out_event_count) {
    return guarded([&]() -> SturdyResult {
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        if (out_duration != nullptr) *out_duration = box->clip->duration;
        if (out_joint_count != nullptr) *out_joint_count = static_cast<uint32_t>(box->clip->channels.size());
        if (out_event_count != nullptr) *out_event_count = static_cast<uint32_t>(box->clip->events.size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_name(SturdyAnimClip clip, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult {
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        return string_out(box->clip->name.cpp_string(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_wrap_time(SturdyAnimClip clip, float time, SturdyBool loop, float *out_time) {
    return guarded([&]() -> SturdyResult {
        if (out_time == nullptr || !std::isfinite(time)) return invalid("out_time must not be null and time must be finite");
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        *out_time = An::wrap_time(*box->clip, time, loop != STURDY_FALSE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_sample(SturdyAnimSkeleton skeleton, SturdyAnimClip clip, float time, SturdyBool loop, float *out_pose, uint64_t float_capacity) {
    return guarded([&]() -> SturdyResult {
        if (out_pose == nullptr || !std::isfinite(time)) return invalid("out_pose must not be null and time must be finite");
        SkeletonBox *sbox = nullptr;
        ClipBox *cbox = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &sbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_clips.get(clip.token, &cbox); r != STURDY_OK) return r;
        const uint32_t n = joints_of(*sbox);
        if (cbox->clip->channels.size() != n) return invalid("the clip was made for a different joint count than the skeleton has");
        if (float_capacity < static_cast<uint64_t>(n) * stride) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_pose is too small");
        An::Pose pose;
        An::sample_clip(*sbox->skeleton, *cbox->clip, time, loop != STURDY_FALSE, pose);
        from_pose(pose, out_pose);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_clip_sample_morph(SturdyAnimClip clip, const char *target, float time, float *out_weights, uint32_t capacity, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr || !std::isfinite(time)) return invalid("out_count must not be null and time must be finite");
        ClipBox *box = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &box); r != STURDY_OK) return r;
        const An::MorphTrack *track = box->clip->find_morph_track(SFT::ustr{target != nullptr ? target : ""});
        if (track == nullptr) return set_error(STURDY_ERROR_OUT_OF_RANGE, "the clip has no such morph track");
        std::vector<float> weights;
        An::sample_weights(*track, time, weights);
        *out_count = static_cast<uint32_t>(weights.size());
        if (out_weights == nullptr) return STURDY_OK;
        if (capacity < weights.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_weights is too small");
        std::copy(weights.begin(), weights.end(), out_weights);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_load_bvh(const char *text, float scale, SturdyBool z_up, SturdyAnimSkeleton *out_skeleton, SturdyAnimClip *out_clip,
                                                  float *out_frame_time) {
    return guarded([&]() -> SturdyResult {
        if (text == nullptr || out_skeleton == nullptr || out_clip == nullptr || !std::isfinite(scale) || scale < 0.0f) return invalid("text and outputs must not be null and scale must be finite and not negative");
        An::BvhOptions options;
        options.scale = scale;
        options.z_up = z_up != STURDY_FALSE;
        auto parsed = An::parse_bvh(SFT::ustr{text}, options);
        if (!parsed) return invalid(parsed.error().cpp_string().c_str());
        if (out_frame_time != nullptr) *out_frame_time = parsed->frame_time;
        if (const SturdyResult r = new_skeleton(std::move(parsed->skeleton), out_skeleton); r != STURDY_OK) return r;
        return new_clip(std::move(parsed->clip), out_clip);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_solve_two_bone(SturdyAnimSkeleton skeleton, float *pose, uint32_t root, uint32_t mid, uint32_t tip, const float *target,
                                                        const float *pole, float weight, SturdyBool *out_reached) {
    return guarded([&]() -> SturdyResult {
        if (pose == nullptr || target == nullptr) return invalid("pose and target must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        const uint32_t n = joints_of(*box);
        if (root >= n || mid >= n || tip >= n) return set_error(STURDY_ERROR_OUT_OF_RANGE, "a joint index is out of range");
        if (box->skeleton->parents[mid] != root || box->skeleton->parents[tip] != mid) return invalid("mid must be a child of root and tip a child of mid");
        if (!pose_ok(pose, n) || !finite_all(target, 3) || (pole != nullptr && !finite_all(pole, 3)) || !std::isfinite(weight)) return invalid("pose, target, pole and weight must be finite");
        An::TwoBoneIk ik;
        ik.root = root;
        ik.mid = mid;
        ik.tip = tip;
        ik.target = vec3_of(target);
        if (pole != nullptr) ik.pole = vec3_of(pole);
        ik.weight = weight;
        An::Pose p = to_pose(pose, n);
        const bool reached = An::solve_two_bone(*box->skeleton, p, ik);
        from_pose(p, pose);
        if (out_reached != nullptr) *out_reached = reached ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_solve_look_at(SturdyAnimSkeleton skeleton, float *pose, uint32_t joint, const float *forward_axis, const float *target, float weight,
                                                       float max_angle_degrees) {
    return guarded([&]() -> SturdyResult {
        if (pose == nullptr || target == nullptr) return invalid("pose and target must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        const uint32_t n = joints_of(*box);
        if (joint >= n) return set_error(STURDY_ERROR_OUT_OF_RANGE, "the joint index is out of range");
        if (!pose_ok(pose, n) || !finite_all(target, 3) || (forward_axis != nullptr && !finite_all(forward_axis, 3)) || !std::isfinite(weight) || !std::isfinite(max_angle_degrees)) {
            return invalid("pose, target, axis and numbers must be finite");
        }
        An::LookAtIk ik;
        ik.joint = joint;
        if (forward_axis != nullptr) ik.forward_axis = vec3_of(forward_axis);
        ik.target = vec3_of(target);
        ik.weight = weight;
        ik.max_angle_degrees = max_angle_degrees;
        An::Pose p = to_pose(pose, n);
        An::solve_look_at(*box->skeleton, p, ik);
        from_pose(p, pose);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_solve_chain(SturdyAnimSkeleton skeleton, float *pose, const uint32_t *joints, uint32_t joint_count, const float *target, float weight,
                                                     uint32_t iterations, float tolerance, SturdyBool *out_reached) {
    return guarded([&]() -> SturdyResult {
        if (pose == nullptr || joints == nullptr || target == nullptr || joint_count < 2 || joint_count > 256 || iterations == 0 || iterations > 1000) {
            return invalid("pose, joints and target must not be null, joint_count must be 2 to 256 and iterations 1 to 1000");
        }
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        const uint32_t n = joints_of(*box);
        for (uint32_t i = 0; i < joint_count; ++i) {
            if (joints[i] >= n) return set_error(STURDY_ERROR_OUT_OF_RANGE, "a joint index is out of range");
            if (i > 0 && box->skeleton->parents[joints[i]] != joints[i - 1]) return invalid("each chain joint must be the child of the one before");
        }
        if (!pose_ok(pose, n) || !finite_all(target, 3) || !std::isfinite(weight) || !std::isfinite(tolerance) || tolerance < 0.0f) return invalid("pose, target and numbers must be finite");
        An::ChainIk ik;
        ik.joints.assign(joints, joints + joint_count);
        ik.target = vec3_of(target);
        ik.weight = weight;
        ik.iterations = iterations;
        ik.tolerance = tolerance;
        An::Pose p = to_pose(pose, n);
        const bool reached = An::solve_chain(*box->skeleton, p, ik);
        from_pose(p, pose);
        if (out_reached != nullptr) *out_reached = reached ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_guess_humanoid_map(SturdyAnimSkeleton skeleton, uint32_t *out_joints, SturdyBool *out_usable) {
    return guarded([&]() -> SturdyResult {
        if (out_joints == nullptr) return invalid("out_joints must not be null");
        SkeletonBox *box = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &box); r != STURDY_OK) return r;
        const An::HumanoidMap map = An::guess_humanoid_map(*box->skeleton);
        for (std::size_t i = 0; i < An::humanoid_bone_count; ++i) out_joints[i] = map.joints[i];
        if (out_usable != nullptr) *out_usable = map.usable() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_normalize_joint_name(const char *name, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) return invalid("name must not be null");
        return string_out(An::normalize_joint_name(SFT::ustr{name}).cpp_string(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_remap_clip_by_name(SturdyAnimClip clip, SturdyAnimSkeleton target, SturdyAnimClip *out_clip) {
    return guarded([&]() -> SturdyResult {
        if (out_clip == nullptr) return invalid("out_clip must not be null");
        ClipBox *cbox = nullptr;
        SkeletonBox *sbox = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &cbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_skeletons.get(target.token, &sbox); r != STURDY_OK) return r;
        return new_clip(An::remap_clip_by_name(*cbox->clip, *sbox->skeleton), out_clip);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_retarget_clip(SturdyAnimClip clip, SturdyAnimSkeleton source, const uint32_t *source_map, SturdyAnimSkeleton target,
                                                       const uint32_t *target_map, float sample_rate, float hips_translation_scale, SturdyBool copy_matching_bones,
                                                       SturdyAnimClip *out_clip) {
    return guarded([&]() -> SturdyResult {
        if (source_map == nullptr || target_map == nullptr || out_clip == nullptr || !std::isfinite(sample_rate) || sample_rate < 0.0f || !std::isfinite(hips_translation_scale)) {
            return invalid("maps and out_clip must not be null and the numbers must be finite");
        }
        ClipBox *cbox = nullptr;
        SkeletonBox *sbox = nullptr;
        SkeletonBox *tbox = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &cbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_skeletons.get(source.token, &sbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_skeletons.get(target.token, &tbox); r != STURDY_OK) return r;
        if (!map_ok(source_map, joints_of(*sbox)) || !map_ok(target_map, joints_of(*tbox))) return set_error(STURDY_ERROR_OUT_OF_RANGE, "a humanoid map names a joint the skeleton lacks");
        if (cbox->clip->channels.size() != joints_of(*sbox)) return invalid("the clip was made for a different joint count than the source skeleton has");
        An::RetargetOptions options;
        if (sample_rate > 0.0f) options.sample_rate = sample_rate;
        options.hips_translation_scale = hips_translation_scale;
        options.copy_matching_bones = copy_matching_bones != STURDY_FALSE;
        return new_clip(An::retarget_clip(*cbox->clip, *sbox->skeleton, map_of(source_map), *tbox->skeleton, map_of(target_map), options), out_clip);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_adapt_clip(SturdyAnimClip clip, SturdyAnimSkeleton source, SturdyAnimSkeleton target, float sample_rate, SturdyAnimClip *out_clip) {
    return guarded([&]() -> SturdyResult {
        if (out_clip == nullptr || !std::isfinite(sample_rate) || sample_rate < 0.0f) return invalid("out_clip must not be null and sample_rate must be finite and not negative");
        ClipBox *cbox = nullptr;
        SkeletonBox *sbox = nullptr;
        SkeletonBox *tbox = nullptr;
        if (const SturdyResult r = g_clips.get(clip.token, &cbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_skeletons.get(source.token, &sbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_skeletons.get(target.token, &tbox); r != STURDY_OK) return r;
        if (cbox->clip->channels.size() != joints_of(*sbox)) return invalid("the clip was made for a different joint count than the source skeleton has");
        An::RetargetOptions options;
        if (sample_rate > 0.0f) options.sample_rate = sample_rate;
        return new_clip(An::adapt_clip(*cbox->clip, *sbox->skeleton, *tbox->skeleton, options), out_clip);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_skin_vertices(const float *skin_matrices, uint32_t matrix_count, uint32_t count, const uint32_t *joints, const float *weights,
                                                       const float *positions, const float *normals, const float *tangents, float *out_positions, float *out_normals,
                                                       float *out_tangents) {
    return guarded([&]() -> SturdyResult {
        if (skin_matrices == nullptr || joints == nullptr || weights == nullptr || positions == nullptr || out_positions == nullptr || matrix_count == 0) {
            return invalid("matrices, joints, weights, positions and out_positions must not be null and matrix_count must not be zero");
        }
        if ((normals != nullptr) != (out_normals != nullptr) || (tangents != nullptr) != (out_tangents != nullptr)) return invalid("normals and tangents need their outputs, and the reverse");
        if (!finite_all(skin_matrices, static_cast<std::size_t>(matrix_count) * 16) || !finite_all(weights, static_cast<std::size_t>(count) * 4) ||
            !finite_all(positions, static_cast<std::size_t>(count) * 3) || (normals != nullptr && !finite_all(normals, static_cast<std::size_t>(count) * 3)) ||
            (tangents != nullptr && !finite_all(tangents, static_cast<std::size_t>(count) * 3))) {
            return invalid("matrices, weights and vertex data must be finite");
        }
        std::vector<glm::mat4> matrices(matrix_count);
        std::memcpy(matrices.data(), skin_matrices, sizeof(glm::mat4) * matrix_count);
        for (uint32_t v = 0; v < count; ++v) {
            const glm::uvec4 j{joints[v * 4], joints[v * 4 + 1], joints[v * 4 + 2], joints[v * 4 + 3]};
            const glm::vec4 w{weights[v * 4], weights[v * 4 + 1], weights[v * 4 + 2], weights[v * 4 + 3]};
            const glm::vec3 n = normals != nullptr ? vec3_of(normals + v * 3) : glm::vec3{0.0f, 1.0f, 0.0f};
            const glm::vec3 t = tangents != nullptr ? vec3_of(tangents + v * 3) : glm::vec3{1.0f, 0.0f, 0.0f};
            const An::SkinnedVertex out = An::skin_vertex(matrices, j, w, vec3_of(positions + v * 3), n, t);
            std::memcpy(out_positions + v * 3, &out.position, sizeof(glm::vec3));
            if (out_normals != nullptr) std::memcpy(out_normals + v * 3, &out.normal, sizeof(glm::vec3));
            if (out_tangents != nullptr) std::memcpy(out_tangents + v * 3, &out.tangent, sizeof(glm::vec3));
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_morph_create(uint32_t vertex_count, uint32_t target_count, const char *const *names, const float *position_deltas,
                                                      const float *normal_deltas, const float *default_weights, SturdyAnimMorphSet *out_set) {
    return guarded([&]() -> SturdyResult {
        if (out_set == nullptr || names == nullptr || position_deltas == nullptr || vertex_count == 0 || target_count == 0 || target_count > 4096) {
            return invalid("names, position_deltas and out_set must not be null, vertex_count must not be zero and target_count must be 1 to 4096");
        }
        const std::size_t per_target = static_cast<std::size_t>(vertex_count) * 3;
        if (!finite_all(position_deltas, per_target * target_count) || (normal_deltas != nullptr && !finite_all(normal_deltas, per_target * target_count)) ||
            (default_weights != nullptr && !finite_all(default_weights, target_count))) {
            return invalid("deltas and weights must be finite");
        }
        An::MorphBuilder builder(vertex_count);
        for (uint32_t t = 0; t < target_count; ++t) {
            if (names[t] == nullptr) return invalid("a target name is null");
            std::vector<glm::vec3> positions(vertex_count), normals;
            std::memcpy(positions.data(), position_deltas + per_target * t, sizeof(float) * per_target);
            if (normal_deltas != nullptr) {
                normals.resize(vertex_count);
                std::memcpy(normals.data(), normal_deltas + per_target * t, sizeof(float) * per_target);
            }
            builder.add_target(SFT::UString::from_c_str(names[t]), positions, normals, default_weights != nullptr ? default_weights[t] : 0.0f);
        }
        out_set->token = g_morphs.add(std::make_unique<MorphBox>(MorphBox{builder.build()}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_morph_release(SturdyAnimMorphSet set) {
    return guarded([&]() -> SturdyResult { return g_morphs.release(set.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_morph_info(SturdyAnimMorphSet set, uint32_t *out_vertex_count, uint32_t *out_target_count, uint64_t *out_entry_count) {
    return guarded([&]() -> SturdyResult {
        MorphBox *box = nullptr;
        if (const SturdyResult r = g_morphs.get(set.token, &box); r != STURDY_OK) return r;
        if (out_vertex_count != nullptr) *out_vertex_count = static_cast<uint32_t>(box->set.vertex_count());
        if (out_target_count != nullptr) *out_target_count = box->set.target_count();
        if (out_entry_count != nullptr) *out_entry_count = box->set.entries.size();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_morph_apply(SturdyAnimMorphSet set, uint32_t vertex, const float *weights, float *position, float *normal) {
    return guarded([&]() -> SturdyResult {
        if (weights == nullptr || position == nullptr || normal == nullptr) return invalid("weights, position and normal must not be null");
        MorphBox *box = nullptr;
        if (const SturdyResult r = g_morphs.get(set.token, &box); r != STURDY_OK) return r;
        if (vertex >= box->set.vertex_count()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "vertex out of range");
        if (!finite_all(weights, box->set.target_count()) || !finite_all(position, 3) || !finite_all(normal, 3)) return invalid("weights, position and normal must be finite");
        glm::vec3 p = vec3_of(position), n = vec3_of(normal);
        An::apply_morph(box->set, vertex, std::span<const float>(weights, box->set.target_count()), p, n);
        std::memcpy(position, &p, sizeof(glm::vec3));
        std::memcpy(normal, &n, sizeof(glm::vec3));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_load_json(const char *json, const SturdyAnimClip *clips, uint32_t clip_count, SturdyAnimSkeleton skeleton,
                                                         SturdyAnimGraph *out_graph) {
    return guarded([&]() -> SturdyResult {
        if (json == nullptr || out_graph == nullptr || (clips == nullptr && clip_count != 0)) return invalid("json and out_graph must not be null, nor clips when clip_count is not zero");
        SkeletonBox *sbox = nullptr;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &sbox); r != STURDY_OK) return r;
        // The graph keeps its own copies, so editing a clip afterwards cannot change a graph already made.
        std::vector<std::shared_ptr<const An::Clip>> list;
        for (uint32_t i = 0; i < clip_count; ++i) {
            ClipBox *cbox = nullptr;
            if (const SturdyResult r = g_clips.get(clips[i].token, &cbox); r != STURDY_OK) return r;
            if (cbox->clip->channels.size() != joints_of(*sbox)) return invalid("a clip was made for a different joint count than the skeleton has");
            list.push_back(std::make_shared<const An::Clip>(*cbox->clip));
        }
        auto loaded = An::load_graph_json(SFT::ustr{json}, list, *sbox->skeleton);
        if (!loaded) return invalid(loaded.error().cpp_string().c_str());
        if (const SFT::UString problem = An::validate_graph(*loaded); !problem.empty()) return invalid(problem.cpp_string().c_str());
        out_graph->token = g_graphs.add(std::make_unique<GraphBox>(GraphBox{std::make_shared<const An::GraphDef>(std::move(*loaded))}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_release(SturdyAnimGraph graph) {
    return guarded([&]() -> SturdyResult { return g_graphs.release(graph.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_create(SturdyAnimGraph graph, SturdyAnimSkeleton skeleton, SturdyAnimGraphInstance *out_instance) {
    return guarded([&]() -> SturdyResult {
        if (out_instance == nullptr) return invalid("out_instance must not be null");
        GraphBox *gbox = nullptr;
        SkeletonBox *sbox = nullptr;
        if (const SturdyResult r = g_graphs.get(graph.token, &gbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_skeletons.get(skeleton.token, &sbox); r != STURDY_OK) return r;
        for (const auto &clip : gbox->def->clips) {
            if (clip->channels.size() != joints_of(*sbox)) return invalid("the graph's clips were made for a different joint count than the skeleton has");
        }
        auto box = std::make_unique<InstanceBox>();
        box->def = gbox->def;
        box->skeleton = sbox->skeleton;
        box->instance = std::make_unique<An::GraphInstance>(box->def, std::static_pointer_cast<const An::Skeleton>(box->skeleton));
        out_instance->token = g_instances.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_release(SturdyAnimGraphInstance instance) {
    return guarded([&]() -> SturdyResult { return g_instances.release(instance.token); });
}

#define STURDY_ANIM_WITH_INSTANCE(box)                                                                      \
    InstanceBox *box = nullptr;                                                                             \
    if (const SturdyResult resolved_ = g_instances.get(instance.token, &box); resolved_ != STURDY_OK) return resolved_

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_set_float(SturdyAnimGraphInstance instance, const char *name, float value) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || !std::isfinite(value)) return invalid("name must not be null and value must be finite");
        STURDY_ANIM_WITH_INSTANCE(box);
        box->instance->set_float(SFT::ustr{name}, value);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_set_bool(SturdyAnimGraphInstance instance, const char *name, SturdyBool value) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) return invalid("name must not be null");
        STURDY_ANIM_WITH_INSTANCE(box);
        box->instance->set_bool(SFT::ustr{name}, value != STURDY_FALSE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_set_int(SturdyAnimGraphInstance instance, const char *name, int32_t value) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) return invalid("name must not be null");
        STURDY_ANIM_WITH_INSTANCE(box);
        box->instance->set_int(SFT::ustr{name}, value);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_trigger(SturdyAnimGraphInstance instance, const char *name) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) return invalid("name must not be null");
        STURDY_ANIM_WITH_INSTANCE(box);
        box->instance->set_trigger(SFT::ustr{name});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_get_param(SturdyAnimGraphInstance instance, const char *name, float *out_value) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_value == nullptr) return invalid("name and out_value must not be null");
        STURDY_ANIM_WITH_INSTANCE(box);
        *out_value = box->instance->get_param(SFT::ustr{name});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_update(SturdyAnimGraphInstance instance, float delta_seconds, float *out_pose, uint64_t float_capacity) {
    return guarded([&]() -> SturdyResult {
        if (out_pose == nullptr || !std::isfinite(delta_seconds) || delta_seconds < 0.0f) return invalid("out_pose must not be null and delta_seconds must be finite and not negative");
        STURDY_ANIM_WITH_INSTANCE(box);
        const uint64_t needed = static_cast<uint64_t>(box->skeleton->joint_count()) * stride;
        if (float_capacity < needed) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_pose is too small");
        An::Pose pose;
        box->instance->update(delta_seconds, pose);
        if (pose.size() * stride > float_capacity) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_pose is too small");
        from_pose(pose, out_pose);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_event_count(SturdyAnimGraphInstance instance, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) return invalid("out_count must not be null");
        STURDY_ANIM_WITH_INSTANCE(box);
        *out_count = static_cast<uint32_t>(box->instance->events().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_event(SturdyAnimGraphInstance instance, uint32_t index, char *name_buffer, uint64_t name_capacity,
                                                              uint64_t *out_name_length, float *out_clip_time) {
    return guarded([&]() -> SturdyResult {
        STURDY_ANIM_WITH_INSTANCE(box);
        const auto &events = box->instance->events();
        if (index >= events.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "event index out of range");
        if (out_clip_time != nullptr) *out_clip_time = events[index].clip_time;
        return string_out(events[index].name.cpp_string(), name_buffer, name_capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_root_motion(SturdyAnimGraphInstance instance, float *out_translation, float *out_rotation) {
    return guarded([&]() -> SturdyResult {
        if (out_translation == nullptr || out_rotation == nullptr) return invalid("out_translation and out_rotation must not be null");
        STURDY_ANIM_WITH_INSTANCE(box);
        const An::RootMotionDelta &delta = box->instance->root_motion();
        out_translation[0] = delta.translation.x;
        out_translation[1] = delta.translation.y;
        out_translation[2] = delta.translation.z;
        out_rotation[0] = delta.rotation.x;
        out_rotation[1] = delta.rotation.y;
        out_rotation[2] = delta.rotation.z;
        out_rotation[3] = delta.rotation.w;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_state(SturdyAnimGraphInstance instance, char *buffer, uint64_t capacity, uint64_t *out_length,
                                                              SturdyBool *out_in_transition) {
    return guarded([&]() -> SturdyResult {
        STURDY_ANIM_WITH_INSTANCE(box);
        if (out_in_transition != nullptr) *out_in_transition = box->instance->in_transition() ? STURDY_TRUE : STURDY_FALSE;
        return string_out(box->instance->current_state_name().cpp_string(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_anim_graph_instance_reset(SturdyAnimGraphInstance instance) {
    return guarded([&]() -> SturdyResult {
        STURDY_ANIM_WITH_INSTANCE(box);
        box->instance->reset();
        return STURDY_OK;
    });
}

} // extern "C"
