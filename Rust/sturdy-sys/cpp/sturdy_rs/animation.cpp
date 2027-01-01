#include "sturdy_rs/animation.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <Animation/Bvh.hpp>
#include <Animation/GraphJson.hpp>
#include <Animation/Ik.hpp>
#include <Animation/Retarget.hpp>
#include <Animation/Skin.hpp>

#include "sturdy_rs/animation_bridge.h"

namespace sturdy_rs::animation {
    namespace {

        namespace An = SFT::Animation;

        constexpr std::uint32_t stride = 10;
        constexpr std::uint32_t max_joints = 65536;

        [[noreturn]] void fail(const char *message) { throw std::invalid_argument(message); }

        template <class Span>
        [[nodiscard]] bool finite_all(const Span &values) noexcept {
            return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
        }

        template <std::size_t N>
        [[nodiscard]] bool finite_all(const std::array<float, N> &values) noexcept {
            return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
        }

        [[nodiscard]] glm::vec3 vec3(const std::array<float, 3> &v) noexcept { return {v[0], v[1], v[2]}; }

        /// A pose of `joints` joints; its size, finite numbers and usable rotations are checked.
        [[nodiscard]] An::Pose to_pose(rust::Slice<const float> values, std::uint32_t joints) {
            if (values.size() != static_cast<std::size_t>(joints) * stride) {
                fail("a pose must hold joint_count * 10 floats");
            }
            if (!finite_all(values)) {
                fail("a pose must hold finite numbers");
            }
            An::Pose pose(joints);
            for (std::uint32_t j = 0; j < joints; ++j) {
                const float *p = values.data() + static_cast<std::size_t>(j) * stride;
                if (p[3] * p[3] + p[4] * p[4] + p[5] * p[5] + p[6] * p[6] < 1e-12f) {
                    fail("a pose's rotations must not be zero");
                }
                pose[j].translation = {p[0], p[1], p[2]};
                pose[j].rotation = glm::normalize(glm::quat(p[6], p[3], p[4], p[5]));
                pose[j].scale = {p[7], p[8], p[9]};
            }
            return pose;
        }

        [[nodiscard]] rust::Vec<float> from_pose(const An::Pose &pose) {
            rust::Vec<float> out;
            out.reserve(pose.size() * stride);
            for (const An::JointTransform &j : pose) {
                for (const float v : {j.translation.x, j.translation.y, j.translation.z, j.rotation.x, j.rotation.y, j.rotation.z, j.rotation.w, j.scale.x, j.scale.y, j.scale.z}) {
                    out.push_back(v);
                }
            }
            return out;
        }

        void write_pose(const An::Pose &pose, rust::Slice<float> out) {
            for (std::size_t j = 0; j < pose.size(); ++j) {
                const An::JointTransform &t = pose[j];
                const float v[10] = {t.translation.x, t.translation.y, t.translation.z, t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w, t.scale.x, t.scale.y, t.scale.z};
                std::memcpy(out.data() + j * stride, v, sizeof(v));
            }
        }

        [[nodiscard]] rust::Vec<float> from_matrices(const std::vector<glm::mat4> &matrices) {
            rust::Vec<float> out;
            for (const glm::mat4 &m : matrices) {
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        out.push_back(m[c][r]);
                    }
                }
            }
            return out;
        }

        [[nodiscard]] std::uint32_t joints_of(const SkeletonObj &s) noexcept { return static_cast<std::uint32_t>(s.skeleton->joint_count()); }

        [[nodiscard]] An::Track make_track(std::uint8_t interpolation, rust::Slice<const float> times, rust::Slice<const float> values, std::uint32_t components) {
            if (interpolation > 2) {
                fail("unknown interpolation");
            }
            if (times.empty()) {
                fail("a track needs at least one key");
            }
            const std::size_t per_key = static_cast<std::size_t>(components) * (interpolation == 2 ? 3 : 1);
            if (values.size() != per_key * times.size()) {
                fail("the value count does not match the key count and the property's components");
            }
            if (!finite_all(times) || !finite_all(values)) {
                fail("times and values must be finite");
            }
            for (std::size_t i = 1; i < times.size(); ++i) {
                if (!(times[i] > times[i - 1])) {
                    fail("key times must be strictly increasing");
                }
            }
            An::Track track;
            track.interpolation = static_cast<An::Interpolation>(interpolation);
            track.times.assign(times.begin(), times.end());
            track.values.assign(values.begin(), values.end());
            return track;
        }

        [[nodiscard]] An::HumanoidMap map_of(rust::Slice<const std::uint32_t> joints, std::uint32_t joint_count) {
            if (joints.size() != An::humanoid_bone_count) {
                fail("a humanoid map has 22 entries");
            }
            An::HumanoidMap map;
            for (std::size_t i = 0; i < An::humanoid_bone_count; ++i) {
                if (joints[i] != An::no_joint && joints[i] >= joint_count) {
                    fail("a humanoid map names a joint the skeleton lacks");
                }
                map.joints[i] = joints[i];
            }
            return map;
        }

        [[nodiscard]] std::unique_ptr<ClipObj> clip_obj(An::Clip clip) {
            auto object = std::make_unique<ClipObj>();
            object->clip = std::move(clip);
            return object;
        }

        [[nodiscard]] std::unique_ptr<SkeletonObj> skeleton_obj(An::Skeleton skeleton) {
            auto object = std::make_unique<SkeletonObj>();
            object->skeleton = std::make_shared<An::Skeleton>(std::move(skeleton));
            return object;
        }

        [[nodiscard]] std::string str(rust::Str s) { return std::string(s.data(), s.size()); }

    } // namespace

    std::unique_ptr<SkeletonObj> skeleton_create(const rust::Vec<rust::String> &names, rust::Slice<const std::uint32_t> parents, rust::Slice<const float> rest_pose,
                                                 rust::Slice<const float> inverse_bind) {
        const std::size_t n = parents.size();
        if (n == 0 || n > max_joints || names.size() != n) {
            fail("a skeleton needs 1 to 65536 joints, each with a name and a parent");
        }
        An::Skeleton skeleton;
        skeleton.parents.assign(parents.begin(), parents.end());
        for (const rust::String &name : names) {
            skeleton.names.push_back(SFT::UString::from_c_str(std::string(name).c_str()));
        }
        skeleton.rest_pose = to_pose(rest_pose, static_cast<std::uint32_t>(n));
        skeleton.inverse_bind.assign(n, glm::mat4(1.0f));
        if (!inverse_bind.empty()) {
            if (inverse_bind.size() != n * 16 || !finite_all(inverse_bind)) {
                fail("inverse_bind must be joint_count finite matrices (or empty)");
            }
            std::memcpy(skeleton.inverse_bind.data(), inverse_bind.data(), sizeof(glm::mat4) * n);
        }
        if (!skeleton.valid()) {
            fail("the skeleton is not valid (parents must come before their children)");
        }
        return skeleton_obj(std::move(skeleton));
    }

    std::uint32_t skeleton_joint_count(const SkeletonObj &skeleton) { return joints_of(skeleton); }
    std::uint32_t skeleton_find_joint(const SkeletonObj &skeleton, rust::Str name) { return skeleton.skeleton->find_joint(SFT::ustr{str(name).c_str()}); }

    rust::String skeleton_joint_name(const SkeletonObj &skeleton, std::uint32_t index) {
        if (index >= skeleton.skeleton->names.size()) {
            throw std::out_of_range("joint index out of range");
        }
        return rust::String::lossy(skeleton.skeleton->names[index].cpp_string());
    }

    std::uint32_t skeleton_joint_parent(const SkeletonObj &skeleton, std::uint32_t index) {
        if (index >= skeleton.skeleton->parents.size()) {
            throw std::out_of_range("joint index out of range");
        }
        return skeleton.skeleton->parents[index];
    }

    rust::Vec<float> skeleton_rest_pose(const SkeletonObj &skeleton) { return from_pose(An::rest_pose_of(*skeleton.skeleton)); }

    rust::Vec<float> local_to_model(const SkeletonObj &skeleton, rust::Slice<const float> pose) {
        std::vector<glm::mat4> model;
        An::local_to_model(*skeleton.skeleton, to_pose(pose, joints_of(skeleton)), model);
        return from_matrices(model);
    }

    rust::Vec<float> skin_matrices(const SkeletonObj &skeleton, rust::Slice<const float> pose) {
        std::vector<glm::mat4> skin;
        An::skin_matrices(*skeleton.skeleton, to_pose(pose, joints_of(skeleton)), skin);
        return from_matrices(skin);
    }

    rust::Vec<float> blend_poses(rust::Slice<const float> a, rust::Slice<const float> b, float weight) {
        if (a.size() != b.size() || a.size() % stride != 0 || a.empty() || !std::isfinite(weight)) {
            fail("two poses of the same size and a finite weight are needed");
        }
        const auto joints = static_cast<std::uint32_t>(a.size() / stride);
        An::Pose out;
        An::blend_poses(to_pose(a, joints), to_pose(b, joints), weight, out);
        return from_pose(out);
    }

    rust::Vec<float> apply_additive(rust::Slice<const float> base, rust::Slice<const float> additive, rust::Slice<const float> reference, float weight) {
        if (base.size() != additive.size() || base.size() != reference.size() || base.size() % stride != 0 || base.empty() || !std::isfinite(weight)) {
            fail("three poses of the same size and a finite weight are needed");
        }
        const auto joints = static_cast<std::uint32_t>(base.size() / stride);
        An::Pose out;
        An::apply_additive(to_pose(base, joints), to_pose(additive, joints), to_pose(reference, joints), weight, out);
        return from_pose(out);
    }

    std::unique_ptr<ClipObj> clip_create(rust::Str name, std::uint32_t joint_count) {
        if (joint_count == 0 || joint_count > max_joints) {
            fail("joint_count must be 1 to 65536");
        }
        An::Clip clip;
        clip.name = SFT::UString::from_c_str(str(name).c_str());
        clip.channels.resize(joint_count);
        clip.joint_names.resize(joint_count);
        return clip_obj(std::move(clip));
    }

    void clip_set_track(ClipObj &clip, std::uint32_t joint_index, rust::Str joint_name, std::uint8_t property, std::uint8_t interpolation, rust::Slice<const float> times,
                        rust::Slice<const float> values) {
        if (joint_index >= clip.clip.channels.size()) {
            throw std::out_of_range("joint index out of range");
        }
        if (property > 2) {
            fail("unknown property");
        }
        An::Track track = make_track(interpolation, times, values, property == 1 ? 4 : 3);
        An::JointChannels &channels = clip.clip.channels[joint_index];
        (property == 0 ? channels.translation : property == 1 ? channels.rotation : channels.scale) = std::move(track);
        if (!joint_name.empty()) {
            clip.clip.joint_names[joint_index] = SFT::UString::from_c_str(str(joint_name).c_str());
        }
    }

    void clip_add_event(ClipObj &clip, float time, rust::Str name) {
        if (!std::isfinite(time) || time < 0.0f) {
            fail("an event's time must be finite and not negative");
        }
        clip.clip.events.push_back(An::ClipEvent{time, SFT::UString::from_c_str(str(name).c_str())});
    }

    void clip_add_morph_track(ClipObj &clip, rust::Str target, std::uint32_t weight_count, std::uint8_t interpolation, rust::Slice<const float> times,
                              rust::Slice<const float> values) {
        if (weight_count == 0 || weight_count > 4096) {
            fail("weight_count must be 1 to 4096");
        }
        An::MorphTrack morph;
        morph.target = SFT::UString::from_c_str(str(target).c_str());
        morph.weight_count = weight_count;
        morph.track = make_track(interpolation, times, values, weight_count);
        clip.clip.morph_tracks.push_back(std::move(morph));
    }

    void clip_recompute_duration(ClipObj &clip) { clip.clip.recompute_duration(); }
    float clip_duration(const ClipObj &clip) { return clip.clip.duration; }
    std::uint32_t clip_joint_count(const ClipObj &clip) { return static_cast<std::uint32_t>(clip.clip.channels.size()); }
    std::uint32_t clip_event_count(const ClipObj &clip) { return static_cast<std::uint32_t>(clip.clip.events.size()); }
    rust::String clip_name(const ClipObj &clip) { return rust::String::lossy(clip.clip.name.cpp_string()); }

    float clip_wrap_time(const ClipObj &clip, float time, bool looping) { return std::isfinite(time) ? An::wrap_time(clip.clip, time, looping) : 0.0f; }

    rust::Vec<float> clip_sample(const SkeletonObj &skeleton, const ClipObj &clip, float time, bool looping) {
        if (!std::isfinite(time)) {
            fail("time must be finite");
        }
        if (clip.clip.channels.size() != joints_of(skeleton)) {
            fail("the clip was made for a different joint count than the skeleton has");
        }
        An::Pose pose;
        An::sample_clip(*skeleton.skeleton, clip.clip, time, looping, pose);
        return from_pose(pose);
    }

    rust::Vec<float> clip_sample_morph(const ClipObj &clip, rust::Str target, float time) {
        if (!std::isfinite(time)) {
            fail("time must be finite");
        }
        const An::MorphTrack *track = clip.clip.find_morph_track(SFT::ustr{str(target).c_str()});
        if (track == nullptr) {
            throw std::out_of_range("the clip has no such morph track");
        }
        std::vector<float> weights;
        An::sample_weights(*track, time, weights);
        rust::Vec<float> out;
        for (const float w : weights) {
            out.push_back(w);
        }
        return out;
    }

    BvhResult load_bvh(rust::Str text, float scale, bool z_up) {
        if (!std::isfinite(scale) || scale < 0.0f) {
            fail("scale must be finite and not negative");
        }
        An::BvhOptions options;
        options.scale = scale;
        options.z_up = z_up;
        const std::string source = str(text);
        auto parsed = An::parse_bvh(SFT::ustr{source.c_str()}, options);
        if (!parsed) {
            throw std::invalid_argument(parsed.error().cpp_string());
        }
        return BvhResult{skeleton_obj(std::move(parsed->skeleton)), clip_obj(std::move(parsed->clip)), parsed->frame_time};
    }

    bool solve_two_bone(const SkeletonObj &skeleton, rust::Slice<float> pose, std::uint32_t root, std::uint32_t mid, std::uint32_t tip, std::array<float, 3> target,
                        std::array<float, 3> pole, bool has_pole, float weight) {
        const std::uint32_t n = joints_of(skeleton);
        if (root >= n || mid >= n || tip >= n) {
            throw std::out_of_range("a joint index is out of range");
        }
        if (skeleton.skeleton->parents[mid] != root || skeleton.skeleton->parents[tip] != mid) {
            fail("mid must be a child of root and tip a child of mid");
        }
        if (!finite_all(target) || !finite_all(pole) || !std::isfinite(weight)) {
            fail("target, pole and weight must be finite");
        }
        An::TwoBoneIk ik;
        ik.root = root;
        ik.mid = mid;
        ik.tip = tip;
        ik.target = vec3(target);
        if (has_pole) {
            ik.pole = vec3(pole);
        }
        ik.weight = weight;
        An::Pose p = to_pose(rust::Slice<const float>(pose.data(), pose.size()), n);
        const bool reached = An::solve_two_bone(*skeleton.skeleton, p, ik);
        write_pose(p, pose);
        return reached;
    }

    void solve_look_at(const SkeletonObj &skeleton, rust::Slice<float> pose, std::uint32_t joint, std::array<float, 3> forward_axis, std::array<float, 3> target, float weight,
                       float max_angle_degrees) {
        const std::uint32_t n = joints_of(skeleton);
        if (joint >= n) {
            throw std::out_of_range("the joint index is out of range");
        }
        if (!finite_all(forward_axis) || !finite_all(target) || !std::isfinite(weight) || !std::isfinite(max_angle_degrees)) {
            fail("axis, target and numbers must be finite");
        }
        An::LookAtIk ik;
        ik.joint = joint;
        ik.forward_axis = vec3(forward_axis);
        ik.target = vec3(target);
        ik.weight = weight;
        ik.max_angle_degrees = max_angle_degrees;
        An::Pose p = to_pose(rust::Slice<const float>(pose.data(), pose.size()), n);
        An::solve_look_at(*skeleton.skeleton, p, ik);
        write_pose(p, pose);
    }

    bool solve_chain(const SkeletonObj &skeleton, rust::Slice<float> pose, rust::Slice<const std::uint32_t> joints, std::array<float, 3> target, float weight,
                     std::uint32_t iterations, float tolerance) {
        const std::uint32_t n = joints_of(skeleton);
        if (joints.size() < 2 || joints.size() > 256 || iterations == 0 || iterations > 1000) {
            fail("a chain has 2 to 256 joints and 1 to 1000 iterations");
        }
        for (std::size_t i = 0; i < joints.size(); ++i) {
            if (joints[i] >= n) {
                throw std::out_of_range("a joint index is out of range");
            }
            if (i > 0 && skeleton.skeleton->parents[joints[i]] != joints[i - 1]) {
                fail("each chain joint must be the child of the one before");
            }
        }
        if (!finite_all(target) || !std::isfinite(weight) || !std::isfinite(tolerance) || tolerance < 0.0f) {
            fail("target and numbers must be finite");
        }
        An::ChainIk ik;
        ik.joints.assign(joints.begin(), joints.end());
        ik.target = vec3(target);
        ik.weight = weight;
        ik.iterations = iterations;
        ik.tolerance = tolerance;
        An::Pose p = to_pose(rust::Slice<const float>(pose.data(), pose.size()), n);
        const bool reached = An::solve_chain(*skeleton.skeleton, p, ik);
        write_pose(p, pose);
        return reached;
    }

    HumanoidGuess guess_humanoid_map(const SkeletonObj &skeleton) {
        const An::HumanoidMap map = An::guess_humanoid_map(*skeleton.skeleton);
        HumanoidGuess out{};
        for (const std::uint32_t joint : map.joints) {
            out.joints.push_back(joint);
        }
        out.usable = map.usable();
        return out;
    }

    rust::String normalize_joint_name(rust::Str name) { return rust::String::lossy(An::normalize_joint_name(SFT::ustr{str(name).c_str()}).cpp_string()); }

    std::unique_ptr<ClipObj> remap_clip_by_name(const ClipObj &clip, const SkeletonObj &target) { return clip_obj(An::remap_clip_by_name(clip.clip, *target.skeleton)); }

    std::unique_ptr<ClipObj> retarget_clip(const ClipObj &clip, const SkeletonObj &source, rust::Slice<const std::uint32_t> source_map, const SkeletonObj &target,
                                           rust::Slice<const std::uint32_t> target_map, float sample_rate, float hips_translation_scale, bool copy_matching_bones) {
        if (!std::isfinite(sample_rate) || sample_rate < 0.0f || !std::isfinite(hips_translation_scale)) {
            fail("the numbers must be finite and the sample rate not negative");
        }
        if (clip.clip.channels.size() != joints_of(source)) {
            fail("the clip was made for a different joint count than the source skeleton has");
        }
        An::RetargetOptions options;
        if (sample_rate > 0.0f) {
            options.sample_rate = sample_rate;
        }
        options.hips_translation_scale = hips_translation_scale;
        options.copy_matching_bones = copy_matching_bones;
        return clip_obj(An::retarget_clip(clip.clip, *source.skeleton, map_of(source_map, joints_of(source)), *target.skeleton, map_of(target_map, joints_of(target)), options));
    }

    std::unique_ptr<ClipObj> adapt_clip(const ClipObj &clip, const SkeletonObj &source, const SkeletonObj &target, float sample_rate) {
        if (!std::isfinite(sample_rate) || sample_rate < 0.0f) {
            fail("the sample rate must be finite and not negative");
        }
        if (clip.clip.channels.size() != joints_of(source)) {
            fail("the clip was made for a different joint count than the source skeleton has");
        }
        An::RetargetOptions options;
        if (sample_rate > 0.0f) {
            options.sample_rate = sample_rate;
        }
        return clip_obj(An::adapt_clip(clip.clip, *source.skeleton, *target.skeleton, options));
    }

    SkinnedVertices skin_vertices(rust::Slice<const float> skin_matrices, rust::Slice<const std::uint32_t> joints, rust::Slice<const float> weights,
                                  rust::Slice<const float> positions, rust::Slice<const float> normals, rust::Slice<const float> tangents) {
        if (skin_matrices.empty() || skin_matrices.size() % 16 != 0 || positions.size() % 3 != 0) {
            fail("skin matrices are 16 floats each and positions three");
        }
        const std::size_t count = positions.size() / 3;
        if (joints.size() != count * 4 || weights.size() != count * 4 || (!normals.empty() && normals.size() != positions.size()) ||
            (!tangents.empty() && tangents.size() != positions.size())) {
            fail("each vertex needs four joints, four weights and (optionally) a normal and a tangent");
        }
        if (!finite_all(skin_matrices) || !finite_all(weights) || !finite_all(positions) || !finite_all(normals) || !finite_all(tangents)) {
            fail("matrices, weights and vertex data must be finite");
        }
        std::vector<glm::mat4> matrices(skin_matrices.size() / 16);
        std::memcpy(matrices.data(), skin_matrices.data(), sizeof(float) * skin_matrices.size());
        SkinnedVertices out{};
        for (std::size_t v = 0; v < count; ++v) {
            const glm::uvec4 j{joints[v * 4], joints[v * 4 + 1], joints[v * 4 + 2], joints[v * 4 + 3]};
            const glm::vec4 w{weights[v * 4], weights[v * 4 + 1], weights[v * 4 + 2], weights[v * 4 + 3]};
            const glm::vec3 n = normals.empty() ? glm::vec3{0.0f, 1.0f, 0.0f} : glm::vec3{normals[v * 3], normals[v * 3 + 1], normals[v * 3 + 2]};
            const glm::vec3 t = tangents.empty() ? glm::vec3{1.0f, 0.0f, 0.0f} : glm::vec3{tangents[v * 3], tangents[v * 3 + 1], tangents[v * 3 + 2]};
            const An::SkinnedVertex skinned = An::skin_vertex(matrices, j, w, {positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]}, n, t);
            for (const float f : {skinned.position.x, skinned.position.y, skinned.position.z}) out.positions.push_back(f);
            if (!normals.empty()) {
                for (const float f : {skinned.normal.x, skinned.normal.y, skinned.normal.z}) out.normals.push_back(f);
            }
            if (!tangents.empty()) {
                for (const float f : {skinned.tangent.x, skinned.tangent.y, skinned.tangent.z}) out.tangents.push_back(f);
            }
        }
        return out;
    }

    std::unique_ptr<MorphObj> morph_create(std::uint32_t vertex_count, const rust::Vec<rust::String> &names, rust::Slice<const float> position_deltas,
                                           rust::Slice<const float> normal_deltas, rust::Slice<const float> default_weights) {
        const std::size_t targets = names.size();
        if (vertex_count == 0 || targets == 0 || targets > 4096) {
            fail("a morph set needs vertices and 1 to 4096 targets");
        }
        const std::size_t per_target = static_cast<std::size_t>(vertex_count) * 3;
        if (position_deltas.size() != per_target * targets || (!normal_deltas.empty() && normal_deltas.size() != per_target * targets) ||
            (!default_weights.empty() && default_weights.size() != targets)) {
            fail("deltas are vertex_count * 3 floats per target, and default weights one per target");
        }
        if (!finite_all(position_deltas) || !finite_all(normal_deltas) || !finite_all(default_weights)) {
            fail("deltas and weights must be finite");
        }
        An::MorphBuilder builder(vertex_count);
        for (std::size_t t = 0; t < targets; ++t) {
            std::vector<glm::vec3> positions(vertex_count), normals;
            std::memcpy(positions.data(), position_deltas.data() + per_target * t, sizeof(float) * per_target);
            if (!normal_deltas.empty()) {
                normals.resize(vertex_count);
                std::memcpy(normals.data(), normal_deltas.data() + per_target * t, sizeof(float) * per_target);
            }
            builder.add_target(SFT::UString::from_c_str(std::string(names[t]).c_str()), positions, normals, default_weights.empty() ? 0.0f : default_weights[t]);
        }
        auto object = std::make_unique<MorphObj>();
        object->set = builder.build();
        return object;
    }

    std::uint32_t morph_vertex_count(const MorphObj &set) { return static_cast<std::uint32_t>(set.set.vertex_count()); }
    std::uint32_t morph_target_count(const MorphObj &set) { return set.set.target_count(); }
    std::uint64_t morph_entry_count(const MorphObj &set) { return set.set.entries.size(); }

    MorphedVertex morph_apply(const MorphObj &set, std::uint32_t vertex, rust::Slice<const float> weights, std::array<float, 3> position, std::array<float, 3> normal) {
        if (vertex >= set.set.vertex_count()) {
            throw std::out_of_range("vertex out of range");
        }
        if (weights.size() != set.set.target_count() || !finite_all(weights) || !finite_all(position) || !finite_all(normal)) {
            fail("one finite weight per target, and a finite position and normal, are needed");
        }
        glm::vec3 p = vec3(position), n = vec3(normal);
        An::apply_morph(set.set, vertex, std::span<const float>(weights.data(), weights.size()), p, n);
        return MorphedVertex{{p.x, p.y, p.z}, {n.x, n.y, n.z}};
    }

    std::unique_ptr<ClipSet> clip_set_new() { return std::make_unique<ClipSet>(); }
    void clip_set_add(ClipSet &set, const ClipObj &clip) { set.clips.push_back(std::make_shared<const An::Clip>(clip.clip)); }

    std::unique_ptr<GraphObj> graph_load_json(rust::Str json, const ClipSet &clips, const SkeletonObj &skeleton) {
        for (const auto &clip : clips.clips) {
            if (clip->channels.size() != joints_of(skeleton)) {
                fail("a clip was made for a different joint count than the skeleton has");
            }
        }
        const std::string text = str(json);
        auto loaded = An::load_graph_json(SFT::ustr{text.c_str()}, clips.clips, *skeleton.skeleton);
        if (!loaded) {
            throw std::invalid_argument(loaded.error().cpp_string());
        }
        if (const SFT::UString problem = An::validate_graph(*loaded); !problem.empty()) {
            throw std::invalid_argument(problem.cpp_string());
        }
        auto object = std::make_unique<GraphObj>();
        object->def = std::make_shared<const An::GraphDef>(std::move(*loaded));
        return object;
    }

    std::unique_ptr<InstanceObj> graph_instance_create(const GraphObj &graph, const SkeletonObj &skeleton) {
        for (const auto &clip : graph.def->clips) {
            if (clip->channels.size() != joints_of(skeleton)) {
                fail("the graph's clips were made for a different joint count than the skeleton has");
            }
        }
        auto object = std::make_unique<InstanceObj>();
        object->def = graph.def;
        object->skeleton = skeleton.skeleton;
        object->instance = std::make_unique<An::GraphInstance>(object->def, std::static_pointer_cast<const An::Skeleton>(object->skeleton));
        return object;
    }

    void instance_set_float(InstanceObj &instance, rust::Str name, float value) {
        if (std::isfinite(value)) {
            instance.instance->set_float(SFT::ustr{str(name).c_str()}, value);
        }
    }
    void instance_set_bool(InstanceObj &instance, rust::Str name, bool value) { instance.instance->set_bool(SFT::ustr{str(name).c_str()}, value); }
    void instance_set_int(InstanceObj &instance, rust::Str name, std::int32_t value) { instance.instance->set_int(SFT::ustr{str(name).c_str()}, value); }
    void instance_trigger(InstanceObj &instance, rust::Str name) { instance.instance->set_trigger(SFT::ustr{str(name).c_str()}); }
    float instance_get_param(const InstanceObj &instance, rust::Str name) { return instance.instance->get_param(SFT::ustr{str(name).c_str()}); }

    rust::Vec<float> instance_update(InstanceObj &instance, float delta_seconds) {
        if (!std::isfinite(delta_seconds) || delta_seconds < 0.0f) {
            fail("delta_seconds must be finite and not negative");
        }
        An::Pose pose;
        instance.instance->update(delta_seconds, pose);
        return from_pose(pose);
    }

    rust::Vec<AnimEventDesc> instance_events(const InstanceObj &instance) {
        rust::Vec<AnimEventDesc> out;
        for (const An::FiredEvent &event : instance.instance->events()) {
            out.push_back(AnimEventDesc{rust::String::lossy(event.name.cpp_string()), event.clip_time});
        }
        return out;
    }

    RootMotionDesc instance_root_motion(const InstanceObj &instance) {
        const An::RootMotionDelta &d = instance.instance->root_motion();
        return RootMotionDesc{{d.translation.x, d.translation.y, d.translation.z}, {d.rotation.x, d.rotation.y, d.rotation.z, d.rotation.w}};
    }

    rust::String instance_state_name(const InstanceObj &instance) { return rust::String::lossy(instance.instance->current_state_name().cpp_string()); }
    bool instance_in_transition(const InstanceObj &instance) { return instance.instance->in_transition(); }
    void instance_reset(InstanceObj &instance) { instance.instance->reset(); }

} // namespace sturdy_rs::animation
