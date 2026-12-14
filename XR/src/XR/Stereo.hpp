#pragma once

// Stereo (and quad-view) camera maths, independent of any XR runtime: field of view to projection, pose to view, and the single conservative
// frustum that contains every eye's frustum (for culling and shadow fitting that must not run per eye).
//
// Conventions are OpenXR's and the engine's own: metres, right-handed, +Y up, -Z forward. Projections are 0..1 depth, with the same optional
// reverse-Z as Engine::Camera, so nothing is flipped anywhere between the headset and the shader.

#include <Foundation/Types.hpp>

#include <array>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <span>

namespace SFT::XR {

    /// A view's field of view as four signed half-angles in radians, measured from the view direction. `left` and `down` are negative for an ordinary
    /// (symmetric) view, exactly as OpenXR's `XrFovf` reports them.
    struct Fov {
        f32 left = -0.7853982f;
        f32 right = 0.7853982f;
        f32 up = 0.7853982f;
        f32 down = -0.7853982f;
    };

    /// A rigid transform: where something is and how it is turned.
    struct Pose {
        glm::vec3 position{0.0f};
        glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    /// One eye (or one of four views of a quad-view headset): where it is, relative to the space the views were located in, and what it sees.
    struct EyeView {
        Pose pose;
        Fov fov;
    };

    /// The most views any supported headset reports (two for stereo, four for quad-view headsets).
    inline constexpr u32 max_views = 4;

    /// How `projection_from_fov` maps depth.
    struct ProjectionOptions {
        f32 near_clip = 0.05f;
        f32 far_clip = 1000.0f;
        /// Near maps to depth 1 and far to 0 (better precision for a floating-point depth buffer); matches `Engine::Camera::set_reverse_z`.
        bool reverse_z = false;
        /// Ignore `far_clip`: the far plane is at infinity.
        bool infinite_far = false;
    };

    /// The views of one frame.
    struct StereoViews {
        std::array<EyeView, max_views> eyes{};
        u32 count = 0;

        /// The distance between the first two eyes, in metres; 0 with fewer than two views.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] f32 interpupillary_distance() const noexcept;
    };

    /// A single view that contains the frusta of several eyes: the eyes' common orientation, an apex pulled back far enough that every eye lies inside,
    /// and the union of their angles. Anything visible to any eye is inside it, so it is safe to cull, fit shadow cascades and bin lights against once.
    struct CullingView {
        Pose pose;
        Fov fov;
    };

    /// Builds an asymmetric perspective projection from a field of view: right-handed, +Y up, depth 0..1.
    ///
    /// @param fov Half-angles in radians; `right > left` and `up > down` are required.
    /// @param options Near/far planes and depth direction.
    ///
    /// @return The projection matrix, or the identity when `fov` or the planes are degenerate.
    /// @note This function does not throw exceptions.
    [[nodiscard]] glm::mat4 projection_from_fov(const Fov &fov, const ProjectionOptions &options) noexcept;

    /// The pose as a matrix taking local coordinates to the pose's parent space.
    ///
    /// @param pose Pose to convert.
    ///
    /// @return The transform.
    /// @note This function does not throw exceptions.
    [[nodiscard]] glm::mat4 pose_matrix(const Pose &pose) noexcept;

    /// The view matrix of something at `pose`: the inverse of `pose_matrix`.
    ///
    /// @param pose Where the eye is.
    ///
    /// @return World (parent space) to view space.
    /// @note This function does not throw exceptions.
    [[nodiscard]] glm::mat4 view_from_pose(const Pose &pose) noexcept;

    /// `child` expressed in the space `parent` is expressed in: a tracked eye pose placed in the world by the rig (play space) pose.
    ///
    /// @param parent Pose of the child's space in the outer space.
    /// @param child Pose in the parent's space.
    ///
    /// @return The combined pose.
    /// @note This function does not throw exceptions.
    [[nodiscard]] Pose compose(const Pose &parent, const Pose &child) noexcept;

    /// The single view containing every eye in `eyes`.
    ///
    /// @param eyes One to `max_views` eye views, all in the same space.
    ///
    /// @return The containing view; a lone eye is returned as is, and an empty span gives a default view at the origin.
    /// @note This function does not throw exceptions.
    [[nodiscard]] CullingView culling_view(std::span<const EyeView> eyes) noexcept;

} // namespace SFT::XR
