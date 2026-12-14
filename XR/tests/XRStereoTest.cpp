// Stereo view maths: field of view to asymmetric projection (forward, reverse and infinite depth), pose to view, composing a tracked pose with a rig, and
// the single culling view that must contain every eye's frustum.

#include <XR/Stereo.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <iostream>

using namespace SFT::XR;
using SFT::f32;
using SFT::u32;

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    bool near_equal(f32 a, f32 b, f32 tolerance = 1e-4f) { return std::fabs(a - b) <= tolerance; }

    bool near_equal(glm::vec3 a, glm::vec3 b, f32 tolerance = 1e-4f) { return glm::length(a - b) <= tolerance; }

    /// Clip-space result of projecting a view-space point.
    glm::vec3 ndc(const glm::mat4 &projection, glm::vec3 view_point) {
        const glm::vec4 clip = projection * glm::vec4(view_point, 1.0f);
        return glm::vec3(clip) / clip.w;
    }

    /// Whether a world-space point is inside the frustum of (view, projection), with a small tolerance on the edges.
    bool inside(const glm::mat4 &view, const glm::mat4 &projection, glm::vec3 world_point, f32 slack = 1e-3f) {
        const glm::vec4 clip = projection * view * glm::vec4(world_point, 1.0f);
        if (clip.w <= 0.0f) {
            return false;
        }
        const f32 w = clip.w * (1.0f + slack);
        return std::fabs(clip.x) <= w && std::fabs(clip.y) <= w && clip.z >= -clip.w * slack && clip.z <= w;
    }

    Fov symmetric(f32 half_angle) { return Fov{-half_angle, half_angle, half_angle, -half_angle}; }

} // namespace

int main() {
    // ---- projection: a symmetric 90 degree view has unit focal lengths and maps near/far to 0/1 ----
    {
        ProjectionOptions options;
        options.near_clip = 0.1f;
        options.far_clip = 100.0f;
        const glm::mat4 p = projection_from_fov(symmetric(glm::quarter_pi<f32>()), options);
        check(near_equal(p[0][0], 1.0f) && near_equal(p[1][1], 1.0f), "a 90 degree symmetric fov has focal length 1");
        check(near_equal(p[2][0], 0.0f) && near_equal(p[2][1], 0.0f), "a symmetric fov has no off-axis shear");
        check(near_equal(ndc(p, {0.0f, 0.0f, -0.1f}).z, 0.0f), "the near plane maps to depth 0");
        check(near_equal(ndc(p, {0.0f, 0.0f, -100.0f}).z, 1.0f), "the far plane maps to depth 1");
        check(near_equal(ndc(p, {1.0f, 1.0f, -1.0f}).x, 1.0f) && near_equal(ndc(p, {1.0f, 1.0f, -1.0f}).y, 1.0f), "the view edge lands on the NDC edge");

        // The same result as the engine's own perspective projection for a symmetric view: the two cameras must agree.
        const glm::mat4 reference = glm::perspectiveRH_ZO(glm::half_pi<f32>(), 1.0f, 0.1f, 100.0f);
        bool same = true;
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                same = same && near_equal(p[c][r], reference[c][r], 1e-3f);
            }
        }
        check(same, "a symmetric fov reproduces glm::perspectiveRH_ZO (the engine's camera projection)");
    }

    // ---- an asymmetric fov: the edges of the view land exactly on the NDC edges ----
    {
        const Fov fov{-0.9f, 0.6f, 0.7f, -0.5f};
        ProjectionOptions options;
        const glm::mat4 p = projection_from_fov(fov, options);
        const f32 depth = 2.0f;
        check(near_equal(ndc(p, {std::tan(fov.left) * depth, 0.0f, -depth}).x, -1.0f), "the left edge of an asymmetric fov is NDC -1");
        check(near_equal(ndc(p, {std::tan(fov.right) * depth, 0.0f, -depth}).x, 1.0f), "the right edge of an asymmetric fov is NDC +1");
        check(near_equal(ndc(p, {0.0f, std::tan(fov.up) * depth, -depth}).y, 1.0f), "the top edge is NDC +1 (+Y up)");
        check(near_equal(ndc(p, {0.0f, std::tan(fov.down) * depth, -depth}).y, -1.0f), "the bottom edge is NDC -1");
        check(p[2][0] != 0.0f, "an asymmetric fov has off-axis shear");
    }

    // ---- reverse depth and an infinite far plane ----
    {
        ProjectionOptions reversed;
        reversed.near_clip = 0.1f;
        reversed.far_clip = 100.0f;
        reversed.reverse_z = true;
        const glm::mat4 p = projection_from_fov(symmetric(0.8f), reversed);
        check(near_equal(ndc(p, {0.0f, 0.0f, -0.1f}).z, 1.0f), "reverse-Z: the near plane maps to depth 1");
        check(near_equal(ndc(p, {0.0f, 0.0f, -100.0f}).z, 0.0f), "reverse-Z: the far plane maps to depth 0");

        ProjectionOptions infinite;
        infinite.near_clip = 0.1f;
        infinite.infinite_far = true;
        const glm::mat4 q = projection_from_fov(symmetric(0.8f), infinite);
        check(near_equal(ndc(q, {0.0f, 0.0f, -0.1f}).z, 0.0f), "infinite far: the near plane maps to depth 0");
        check(ndc(q, {0.0f, 0.0f, -1.0e6f}).z > 0.99999f && ndc(q, {0.0f, 0.0f, -1.0e6f}).z <= 1.0f, "infinite far: very distant points approach depth 1");

        infinite.reverse_z = true;
        const glm::mat4 r = projection_from_fov(symmetric(0.8f), infinite);
        check(near_equal(ndc(r, {0.0f, 0.0f, -0.1f}).z, 1.0f), "reverse infinite far: the near plane maps to depth 1");
        check(ndc(r, {0.0f, 0.0f, -1.0e6f}).z >= 0.0f && ndc(r, {0.0f, 0.0f, -1.0e6f}).z < 1e-5f, "reverse infinite far: very distant points approach depth 0");
    }

    // ---- degenerate input falls back to the identity instead of producing NaNs ----
    {
        ProjectionOptions bad;
        bad.near_clip = 0.0f;
        check(projection_from_fov(symmetric(0.8f), bad) == glm::mat4(1.0f), "a zero near plane gives the identity");
        ProjectionOptions inverted;
        inverted.near_clip = 10.0f;
        inverted.far_clip = 1.0f;
        check(projection_from_fov(symmetric(0.8f), inverted) == glm::mat4(1.0f), "far <= near gives the identity");
        check(projection_from_fov(Fov{0.5f, -0.5f, 0.5f, -0.5f}, ProjectionOptions{}) == glm::mat4(1.0f), "an inverted fov gives the identity");
    }

    // ---- pose -> view is the inverse of pose -> world ----
    {
        const Pose pose{{1.0f, 2.0f, 3.0f}, glm::angleAxis(glm::half_pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f))};
        const glm::mat4 world = pose_matrix(pose);
        const glm::mat4 view = view_from_pose(pose);
        const glm::mat4 product = view * world;
        bool identity = true;
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                identity = identity && near_equal(product[c][r], c == r ? 1.0f : 0.0f);
            }
        }
        check(identity, "view_from_pose is the inverse of pose_matrix");
        // Turned 90 degrees left about +Y, the eye's forward (-Z) points along -X in the world.
        check(near_equal(glm::vec3(world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)), {-1.0f, 0.0f, 0.0f}), "a +90 degree yaw about +Y turns forward (-Z) to -X");
        check(near_equal(glm::vec3(view * glm::vec4(1.0f, 2.0f, 3.0f, 1.0f)), {0.0f, 0.0f, 0.0f}), "the eye's own position is the view-space origin");
    }

    // ---- composing a tracked eye with the rig that places the player in the world ----
    {
        const Pose rig{{10.0f, 0.0f, 0.0f}, glm::angleAxis(glm::pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f))};
        const Pose eye{{0.0f, 1.6f, -1.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)};
        const Pose world = compose(rig, eye);
        // Turned half a revolution, the rig's -Z is +Z and its +X is -X.
        check(near_equal(world.position, {10.0f, 1.6f, 1.0f}), "composing rotates the child's position by the parent's orientation");
        const glm::mat4 via_matrix = pose_matrix(rig) * pose_matrix(eye);
        check(near_equal(glm::vec3(via_matrix[3]), world.position), "compose agrees with matrix multiplication");
    }

    // ---- interpupillary distance ----
    {
        StereoViews views;
        check(views.interpupillary_distance() == 0.0f, "no views have no IPD");
        views.count = 2;
        views.eyes[0].pose.position = {-0.032f, 0.0f, 0.0f};
        views.eyes[1].pose.position = {0.032f, 0.0f, 0.0f};
        check(near_equal(views.interpupillary_distance(), 0.064f), "IPD is the distance between the first two eyes");
    }

    // ---- the culling view contains both eyes' frusta ----
    {
        const std::array<EyeView, 2> eyes{EyeView{Pose{{-0.032f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}, Fov{-0.95f, 0.85f, 0.9f, -0.9f}},
                                          EyeView{Pose{{0.032f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}, Fov{-0.85f, 0.95f, 0.9f, -0.9f}}};
        const CullingView culling = culling_view(eyes);
        ProjectionOptions options;
        options.near_clip = 0.05f;
        options.far_clip = 200.0f;
        const glm::mat4 culling_view_matrix = view_from_pose(culling.pose);
        const glm::mat4 culling_projection = projection_from_fov(culling.fov, options);
        check(culling.fov.left <= -0.95f + 1e-5f && culling.fov.right >= 0.95f - 1e-5f, "the culling fov spans both eyes' widest angles");
        check(culling.pose.position.z > 0.0f, "the culling apex is pulled behind the eyes so both eyes start inside it");

        // Every point either eye can see must be inside the culling frustum. Sample a lattice and compare membership.
        int sampled = 0;
        int missed = 0;
        for (f32 x = -12.0f; x <= 12.0f; x += 0.75f) {
            for (f32 y = -8.0f; y <= 8.0f; y += 0.75f) {
                for (f32 z = -60.0f; z <= -0.3f; z += 1.9f) {
                    const glm::vec3 point{x, y, z};
                    bool seen = false;
                    ProjectionOptions eye_options = options;
                    for (const EyeView &eye : eyes) {
                        seen = seen || inside(view_from_pose(eye.pose), projection_from_fov(eye.fov, eye_options), point, 0.0f);
                    }
                    if (seen) {
                        ++sampled;
                        if (!inside(culling_view_matrix, culling_projection, point)) {
                            ++missed;
                        }
                    }
                }
            }
        }
        check(sampled > 200, "the lattice test saw a meaningful number of visible points");
        check(missed == 0, "every point visible to either eye is inside the culling frustum");
    }

    // ---- turned eyes (a canted-display headset): the culling view still contains both ----
    {
        const f32 cant = 0.2f;
        const std::array<EyeView, 2> eyes{
            EyeView{Pose{{-0.03f, 0.0f, 0.0f}, glm::angleAxis(cant, glm::vec3(0.0f, 1.0f, 0.0f))}, symmetric(0.8f)},
            EyeView{Pose{{0.03f, 0.0f, 0.0f}, glm::angleAxis(-cant, glm::vec3(0.0f, 1.0f, 0.0f))}, symmetric(0.8f)}};
        const CullingView culling = culling_view(eyes);
        ProjectionOptions options;
        options.far_clip = 100.0f;
        const glm::mat4 cv = view_from_pose(culling.pose);
        const glm::mat4 cp = projection_from_fov(culling.fov, options);
        int missed = 0;
        int sampled = 0;
        for (f32 x = -15.0f; x <= 15.0f; x += 1.0f) {
            for (f32 y = -10.0f; y <= 10.0f; y += 1.0f) {
                for (f32 z = -40.0f; z <= -0.5f; z += 2.3f) {
                    const glm::vec3 point{x, y, z};
                    const bool seen = inside(view_from_pose(eyes[0].pose), projection_from_fov(eyes[0].fov, options), point, 0.0f) ||
                                      inside(view_from_pose(eyes[1].pose), projection_from_fov(eyes[1].fov, options), point, 0.0f);
                    if (seen) {
                        ++sampled;
                        missed += inside(cv, cp, point) ? 0 : 1;
                    }
                }
            }
        }
        check(sampled > 100, "the canted lattice saw visible points");
        check(missed == 0, "canted eyes: every visible point is inside the culling frustum");
        check(culling.fov.right - culling.fov.left > 2.0f * 0.8f, "canted eyes widen the culling fov beyond a single eye's");
    }

    // ---- degenerate inputs ----
    {
        const CullingView none = culling_view({});
        check(none.pose.position == glm::vec3(0.0f), "no eyes give a default view at the origin");
        const EyeView lone{Pose{{1.0f, 2.0f, 3.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}, symmetric(0.7f)};
        const CullingView single = culling_view(std::span<const EyeView>(&lone, 1));
        check(single.pose.position == lone.pose.position && single.fov.left == lone.fov.left, "a lone eye is returned unchanged");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "XRStereoTest: ok\n";
    return 0;
}
