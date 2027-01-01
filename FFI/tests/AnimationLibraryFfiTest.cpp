/// The standalone animation library through the C ABI: skeletons, clips, poses, skinning, IK, retargeting helpers, BVH, morph targets and graphs. CPU only.

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <FFI/Sturdy.h>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            SFT::Foundation::log_error("AnimationLibraryFfiTest: {}", description);
            ++failures;
        }
    }

    bool near(float a, float b, float tolerance = 1e-3f) { return std::fabs(a - b) <= tolerance; }

    /// A joint: translation, identity rotation, unit scale.
    void joint(float *pose, uint32_t index, float x, float y, float z) {
        float *p = pose + index * STURDY_ANIM_POSE_STRIDE;
        const float values[10] = {x, y, z, 0, 0, 0, 1, 1, 1, 1};
        std::memcpy(p, values, sizeof(values));
    }

} // namespace

int main() {
    // A three-joint limb: root at the origin, then two bones one unit long each, pointing up.
    const char *names[3] = {"Root", "Upper", "Lower"};
    const uint32_t parents[3] = {0xFFFFFFFFu, 0, 1};
    float rest[30];
    joint(rest, 0, 0, 0, 0);
    joint(rest, 1, 0, 1, 0);
    joint(rest, 2, 0, 1, 0);
    SturdyAnimSkeleton skeleton{};
    check(sturdy_anim_skeleton_create(3, names, parents, rest, nullptr, &skeleton) == STURDY_OK, "a skeleton is created");
    const uint32_t bad_parents[3] = {0xFFFFFFFFu, 2, 1};
    SturdyAnimSkeleton refused{};
    check(sturdy_anim_skeleton_create(3, names, bad_parents, rest, nullptr, &refused) == STURDY_ERROR_INVALID_ARGUMENT, "a child listed before its parent is refused");

    uint32_t count = 0, found = 0, parent = 0;
    check(sturdy_anim_skeleton_joint_count(skeleton, &count) == STURDY_OK && count == 3, "joint count");
    check(sturdy_anim_skeleton_find_joint(skeleton, "Lower", &found) == STURDY_OK && found == 2, "a joint is found by name");
    check(sturdy_anim_skeleton_find_joint(skeleton, "Nope", &found) == STURDY_OK && found == 0xFFFFFFFFu, "a missing joint is reported");
    check(sturdy_anim_skeleton_joint_parent(skeleton, 2, &parent) == STURDY_OK && parent == 1, "parent");
    char name[32] = {};
    uint64_t length = 0;
    check(sturdy_anim_skeleton_joint_name(skeleton, 1, name, sizeof(name), &length) == STURDY_OK && std::string(name) == "Upper", "joint name");

    float model[48];
    check(sturdy_anim_local_to_model(skeleton, rest, model, 48) == STURDY_OK, "local to model");
    check(near(model[2 * 16 + 13], 2.0f), "the tip sits two units up"); // column 3, y
    check(sturdy_anim_local_to_model(skeleton, rest, model, 10) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short matrix buffer is refused");
    float nan_pose[30];
    std::memcpy(nan_pose, rest, sizeof(rest));
    nan_pose[1] = NAN;
    check(sturdy_anim_local_to_model(skeleton, nan_pose, model, 48) == STURDY_ERROR_INVALID_ARGUMENT, "a NaN pose is refused");

    // A clip that slides the root along +z for a second, with an event in the middle.
    SturdyAnimClip clip{};
    check(sturdy_anim_clip_create("Slide", 3, &clip) == STURDY_OK, "a clip is created");
    const float times[2] = {0.0f, 1.0f};
    const float slide[6] = {0, 0, 0, 0, 0, 2};
    check(sturdy_anim_clip_set_track(clip, 0, "Root", STURDY_ANIM_PROPERTY_TRANSLATION, STURDY_ANIM_INTERPOLATION_LINEAR, 2, times, slide, 6) == STURDY_OK, "a translation track");
    check(sturdy_anim_clip_set_track(clip, 0, "Root", STURDY_ANIM_PROPERTY_TRANSLATION, STURDY_ANIM_INTERPOLATION_LINEAR, 2, times, slide, 5) == STURDY_ERROR_INVALID_ARGUMENT, "a wrong value count is refused");
    const float unordered[2] = {1.0f, 0.0f};
    check(sturdy_anim_clip_set_track(clip, 0, nullptr, STURDY_ANIM_PROPERTY_TRANSLATION, STURDY_ANIM_INTERPOLATION_LINEAR, 2, unordered, slide, 6) == STURDY_ERROR_INVALID_ARGUMENT, "unordered keys are refused");
    check(sturdy_anim_clip_set_track(clip, 9, nullptr, STURDY_ANIM_PROPERTY_TRANSLATION, STURDY_ANIM_INTERPOLATION_LINEAR, 2, times, slide, 6) == STURDY_ERROR_OUT_OF_RANGE, "a missing joint is refused");
    check(sturdy_anim_clip_add_event(clip, 0.25f, "step") == STURDY_OK && sturdy_anim_clip_recompute_duration(clip) == STURDY_OK, "an event, and the duration");
    float duration = 0.0f;
    uint32_t joints = 0, events = 0;
    check(sturdy_anim_clip_info(clip, &duration, &joints, &events) == STURDY_OK && near(duration, 1.0f) && joints == 3 && events == 1, "clip info");

    float pose[30];
    check(sturdy_anim_clip_sample(skeleton, clip, 0.5f, STURDY_FALSE, pose, 30) == STURDY_OK && near(pose[2], 1.0f) && near(pose[11], 1.0f), "the root is halfway along, the rest stay at rest");
    float wrapped = 0.0f;
    check(sturdy_anim_clip_wrap_time(clip, 1.25f, STURDY_TRUE, &wrapped) == STURDY_OK && near(wrapped, 0.25f), "looping wraps the time");
    check(sturdy_anim_clip_wrap_time(clip, 1.25f, STURDY_FALSE, &wrapped) == STURDY_OK && near(wrapped, 1.0f), "not looping clamps it");

    // Blending two poses.
    float other[30], blended[30];
    std::memcpy(other, rest, sizeof(rest));
    joint(other, 0, 0, 0, 4);
    check(sturdy_anim_blend_poses(3, rest, other, 0.25f, blended) == STURDY_OK && near(blended[2], 1.0f), "a quarter of the way between two poses");

    // Two-bone IK: the tip reaches a target to the side.
    float solved[30];
    std::memcpy(solved, rest, sizeof(rest));
    const float target[3] = {1.0f, 1.0f, 0.0f};
    const float pole[3] = {0.0f, 0.0f, 1.0f};
    SturdyBool reached = STURDY_FALSE;
    check(sturdy_anim_solve_two_bone(skeleton, solved, 0, 1, 2, target, pole, 1.0f, &reached) == STURDY_OK && reached != STURDY_FALSE, "two-bone IK reaches a target in range");
    check(sturdy_anim_local_to_model(skeleton, solved, model, 48) == STURDY_OK && near(model[2 * 16 + 12], 1.0f, 0.02f) && near(model[2 * 16 + 13], 1.0f, 0.02f), "and the tip lands on it");
    check(sturdy_anim_solve_two_bone(skeleton, solved, 0, 2, 1, target, nullptr, 1.0f, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a limb whose joints are not parent and child is refused");
    const uint32_t chain[3] = {0, 1, 2};
    std::memcpy(solved, rest, sizeof(rest));
    check(sturdy_anim_solve_chain(skeleton, solved, chain, 3, target, 1.0f, 16, 1e-3f, &reached) == STURDY_OK, "a FABRIK chain solves");
    check(sturdy_anim_solve_look_at(skeleton, solved, 1, nullptr, target, 1.0f, 180.0f) == STURDY_OK, "look-at solves");

    // Skinning: a vertex weighted half to the identity and half to a one-unit shift moves half a unit.
    float matrices[32] = {};
    for (int m = 0; m < 2; ++m) {
        matrices[m * 16] = matrices[m * 16 + 5] = matrices[m * 16 + 10] = matrices[m * 16 + 15] = 1.0f;
    }
    matrices[16 + 12] = 1.0f;
    const uint32_t vertex_joints[4] = {0, 1, 0, 0};
    const float vertex_weights[4] = {0.5f, 0.5f, 0.0f, 0.0f};
    const float position[3] = {0, 0, 0};
    float skinned[3] = {};
    check(sturdy_anim_skin_vertices(matrices, 2, 1, vertex_joints, vertex_weights, position, nullptr, nullptr, skinned, nullptr, nullptr) == STURDY_OK && near(skinned[0], 0.5f), "linear blend skinning");

    // Morph targets: one target moves vertex 1 up by two; half weight moves it one.
    const char *morph_names[1] = {"Smile"};
    const float deltas[6] = {0, 0, 0, 0, 2, 0};
    SturdyAnimMorphSet morph{};
    check(sturdy_anim_morph_create(2, 1, morph_names, deltas, nullptr, nullptr, &morph) == STURDY_OK, "morph targets are built");
    uint32_t vertices = 0, targets = 0;
    uint64_t entries = 0;
    check(sturdy_anim_morph_info(morph, &vertices, &targets, &entries) == STURDY_OK && vertices == 2 && targets == 1 && entries == 1, "only the vertex the target moves is stored");
    float weights[1] = {0.5f};
    float p[3] = {0, 0, 0}, n[3] = {0, 1, 0};
    check(sturdy_anim_morph_apply(morph, 1, weights, p, n) == STURDY_OK && near(p[1], 1.0f), "half weight, half the offset");
    check(sturdy_anim_morph_apply(morph, 5, weights, p, n) == STURDY_ERROR_OUT_OF_RANGE, "a missing vertex is refused");

    // Names and the humanoid map.
    char normalized[32] = {};
    check(sturdy_anim_normalize_joint_name("mixamorig:LeftArm", normalized, sizeof(normalized), &length) == STURDY_OK && std::string(normalized) == "leftarm", "joint names normalise");
    uint32_t map[STURDY_ANIM_HUMANOID_BONES];
    SturdyBool usable = STURDY_TRUE;
    check(sturdy_anim_guess_humanoid_map(skeleton, map, &usable) == STURDY_OK && usable == STURDY_FALSE, "a three-joint limb is not a usable humanoid");

    // Rebinding a clip to a skeleton with the same names.
    SturdyAnimClip remapped{};
    check(sturdy_anim_remap_clip_by_name(clip, skeleton, &remapped) == STURDY_OK, "a clip is rebound by name");
    float remapped_pose[30];
    check(sturdy_anim_clip_sample(skeleton, remapped, 0.5f, STURDY_FALSE, remapped_pose, 30) == STURDY_OK && near(remapped_pose[2], 1.0f), "and still plays the same");

    // BVH.
    const char *bvh = "HIERARCHY\nROOT Hips\n{\n OFFSET 0 0 0\n CHANNELS 6 Xposition Yposition Zposition Zrotation Xrotation Yrotation\n JOINT Spine\n {\n  OFFSET 0 10 0\n"
                      "  CHANNELS 3 Zrotation Xrotation Yrotation\n  End Site\n  {\n   OFFSET 0 10 0\n  }\n }\n}\nMOTION\nFrames: 2\nFrame Time: 0.033333\n"
                      "0 0 0 0 0 0 0 0 0\n0 1 0 0 0 0 0 0 0\n";
    SturdyAnimSkeleton bvh_skeleton{};
    SturdyAnimClip bvh_clip{};
    float frame_time = 0.0f;
    check(sturdy_anim_load_bvh(bvh, 0.0f, STURDY_FALSE, &bvh_skeleton, &bvh_clip, &frame_time) == STURDY_OK && near(frame_time, 0.033333f, 1e-4f), "a BVH file loads");
    check(sturdy_anim_skeleton_joint_count(bvh_skeleton, &count) == STURDY_OK && count == 2, "with its two joints");
    check(sturdy_anim_load_bvh("not a bvh file", 0.0f, STURDY_FALSE, &bvh_skeleton, &bvh_clip, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "garbage is refused");

    // A graph: one clip node, played by an instance.
    const char *graph_json = R"({"nodes": [{"id": "slide", "type": "clip", "clip": "Slide", "loop": true}], "layers": [{"node": "slide"}]})";
    SturdyAnimGraph graph{};
    check(sturdy_anim_graph_load_json(graph_json, &clip, 1, skeleton, &graph) == STURDY_OK, "a graph loads from JSON");
    SturdyAnimGraph missing{};
    check(sturdy_anim_graph_load_json(R"({"nodes":[{"id":"x","type":"clip","clip":"Nope"}]})", &clip, 1, skeleton, &missing) == STURDY_ERROR_INVALID_ARGUMENT, "a graph naming a missing clip is refused");
    SturdyAnimGraphInstance instance{};
    check(sturdy_anim_graph_instance_create(graph, skeleton, &instance) == STURDY_OK, "an instance is made");
    float out_pose[30];
    check(sturdy_anim_graph_instance_update(instance, 0.5f, out_pose, 30) == STURDY_OK && near(out_pose[2], 1.0f, 0.05f), "the instance plays the clip");
    uint32_t fired = 0;
    check(sturdy_anim_graph_instance_event_count(instance, &fired) == STURDY_OK && fired == 1, "the clip's event fired");
    char event_name[16] = {};
    float event_time = 0.0f;
    check(sturdy_anim_graph_instance_event(instance, 0, event_name, sizeof(event_name), &length, &event_time) == STURDY_OK && std::string(event_name) == "step" && near(event_time, 0.25f), "with its name and time");
    float translation[3], rotation[4];
    check(sturdy_anim_graph_instance_root_motion(instance, translation, rotation) == STURDY_OK, "root motion reads");
    check(sturdy_anim_graph_instance_set_float(instance, "speed", 1.0f) == STURDY_OK && sturdy_anim_graph_instance_reset(instance) == STURDY_OK, "parameters and reset");
    check(sturdy_anim_graph_instance_update(instance, 0.5f, out_pose, 10) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short pose buffer is refused");

    // Handles are released, and a released handle expires.
    check(sturdy_anim_graph_instance_release(instance) == STURDY_OK && sturdy_anim_graph_release(graph) == STURDY_OK, "the graph goes");
    check(sturdy_anim_clip_release(clip) == STURDY_OK && sturdy_anim_clip_release(remapped) == STURDY_OK && sturdy_anim_morph_release(morph) == STURDY_OK, "clips and morphs go");
    check(sturdy_anim_skeleton_release(skeleton) == STURDY_OK && sturdy_anim_skeleton_joint_count(skeleton, &count) != STURDY_OK, "a released skeleton expires");

    if (failures != 0) {
        SFT::Foundation::log_error("AnimationLibraryFfiTest: {} check(s) failed", failures);
        return 1;
    }
    SFT::Foundation::log_info("AnimationLibraryFfiTest passed");
    return 0;
}
