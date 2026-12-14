#pragma once

// Everything a frame can submit to the compositor: the stereo projection layer (with optional depth, colour scale/bias, inverted alpha and frame synthesis
// inputs per view) and the layers the runtime composites itself: quad (core), cylinder, equirect, equirect2 and cube. Compositor-side layers cost the app nothing
// to re-render when the head moves (a 360 video, a curved UI panel, a skybox), and the runtime reprojects them at display rate on its own.
//
// Each layer type or per-layer feature needs an extension (`XR_KHR_composition_layer_cylinder`, `..._depth`, ...). Submitting one the runtime does not have is an
// `Unsupported` error naming the extension, before the runtime is called, so a title can check `Instance::features()` up front or fall back.

#include <XR/Session.hpp>

#include <optional>
#include <variant>

namespace SFT::XR {

    /// A rectangle of a swapchain image (and which array layer).
    struct SubImage {
        const Swapchain *swapchain = nullptr;
        u32 array_index = 0;
        i32 x = 0;
        i32 y = 0;
        u32 width = 0;
        u32 height = 0;
    };

    /// Flags common to layers (`XrCompositionLayerFlags`).
    struct LayerFlags {
        bool correct_chromatic_aberration = false;
        /// Blend using the texture's alpha channel.
        bool blend_texture_source_alpha = false;
        /// The colour is not premultiplied by alpha.
        bool unpremultiplied_alpha = false;
        /// Alpha where 1 means transparent (`XR_EXT_composition_layer_inverted_alpha`).
        bool inverted_alpha = false;
    };

    /// `XR_KHR_composition_layer_color_scale_bias`: multiply and offset the layer's colour in the compositor (fades, tints) with no re-render.
    struct ColorScaleBias {
        glm::vec4 scale{1.0f};
        glm::vec4 bias{0.0f};
    };

    enum class EyeVisibility : u32 { Both, Left, Right };

    /// `XR_KHR_composition_layer_depth`: depth for the compositor's reprojection (positional timewarp needs it to be correct for anything near).
    struct DepthInfo {
        SubImage image;
        f32 min_depth = 0.0f;
        f32 max_depth = 1.0f;
        /// The near and far planes the depth was rendered with (reverse-Z swaps which is which: pass what the projection used).
        f32 near_z = 0.05f;
        f32 far_z = 1000.0f;
    };

    /// `XR_EXT_frame_synthesis` inputs for one view: with motion vectors and depth the compositor may synthesize intermediate frames.
    struct FrameSynthesisInfo {
        SubImage motion_vectors;
        glm::vec4 motion_vector_scale{1.0f};
        glm::vec4 motion_vector_offset{0.0f};
        /// How the application's own origin moved since the previous frame (a teleport or locomotion), so the compositor does not read it as motion.
        Pose app_space_delta;
        DepthInfo depth;
        /// The app accepts a relaxed frame interval (the compositor may show a synthesized frame instead of waiting).
        bool relaxed_frame_interval = false;
    };

    /// One eye's image of a projection layer.
    struct LayerView {
        SubImage image;
        /// The pose and field of view the image was rendered with (the located views of this frame).
        EyeView eye;
        std::optional<DepthInfo> depth;
        std::optional<FrameSynthesisInfo> frame_synthesis;
    };

    /// The stereo scene.
    struct ProjectionLayer {
        const Space *space = nullptr;
        std::vector<LayerView> views;
        LayerFlags flags;
        std::optional<ColorScaleBias> color_scale_bias;
    };

    /// A flat rectangle in space (core OpenXR: no extension).
    struct QuadLayer {
        const Space *space = nullptr;
        EyeVisibility eyes = EyeVisibility::Both;
        SubImage image;
        Pose pose;
        /// Width and height in metres.
        glm::vec2 size{1.0f};
        LayerFlags flags;
        std::optional<ColorScaleBias> color_scale_bias;
    };

    /// A curved panel (`XR_KHR_composition_layer_cylinder`).
    struct CylinderLayer {
        const Space *space = nullptr;
        EyeVisibility eyes = EyeVisibility::Both;
        SubImage image;
        Pose pose;
        f32 radius = 1.0f;
        /// Angle covered, radians.
        f32 central_angle = 1.0f;
        f32 aspect_ratio = 1.0f;
        LayerFlags flags;
        std::optional<ColorScaleBias> color_scale_bias;
    };

    /// An equirectangular 360 image by scale and bias (`XR_KHR_composition_layer_equirect`).
    struct EquirectLayer {
        const Space *space = nullptr;
        EyeVisibility eyes = EyeVisibility::Both;
        SubImage image;
        Pose pose;
        f32 radius = 0.0f; // 0 = infinitely far
        glm::vec2 scale{1.0f};
        glm::vec2 bias{0.0f};
        LayerFlags flags;
        std::optional<ColorScaleBias> color_scale_bias;
    };

    /// An equirectangular image by angles (`XR_KHR_composition_layer_equirect2`): partial spheres, 180 degree video.
    struct Equirect2Layer {
        const Space *space = nullptr;
        EyeVisibility eyes = EyeVisibility::Both;
        SubImage image;
        Pose pose;
        f32 radius = 0.0f;
        f32 central_horizontal_angle = 6.2831853f;
        f32 upper_vertical_angle = 1.5707963f;
        f32 lower_vertical_angle = -1.5707963f;
        LayerFlags flags;
        std::optional<ColorScaleBias> color_scale_bias;
    };

    /// A cube-map skybox (`XR_KHR_composition_layer_cube`): `swapchain` must have been created with `face_count` 6 (not exposed yet: cube swapchains).
    struct CubeLayer {
        const Space *space = nullptr;
        EyeVisibility eyes = EyeVisibility::Both;
        const Swapchain *swapchain = nullptr;
        u32 array_index = 0;
        glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
        LayerFlags flags;
        std::optional<ColorScaleBias> color_scale_bias;
    };

    using Layer = std::variant<ProjectionLayer, QuadLayer, CylinderLayer, EquirectLayer, Equirect2Layer, CubeLayer>;

    /// Submits the frame with these layers, in order (first is at the back). Must follow `Session::begin_frame`, exactly as `Session::end_frame` must.
    ///
    /// @param session The session.
    /// @param display_time `FrameState::predicted_display_time`.
    /// @param blend_mode How the frame composites with the real world.
    /// @param layers The layers; empty submits a frame with nothing.
    ///
    /// @return Success, `Unsupported` naming the extension for a layer type or feature the runtime lacks, `Contract` for a malformed layer or a misordered call, or
    ///         the runtime's error.
    [[nodiscard]] Expected<void> submit_frame(Session &session, i64 display_time, XrEnvironmentBlendMode blend_mode, std::span<const Layer> layers);

    /// `submit_frame` with the frame's projection layer given directly, followed by `extra_layers`: the per-frame form for a render loop, which keeps one
    /// `ProjectionLayer` and refills it each frame instead of copying it into a `Layer` (a vector per frame). After the first frame this allocates nothing.
    ///
    /// @param session The session.
    /// @param display_time `FrameState::predicted_display_time`.
    /// @param blend_mode How the frame composites with the real world.
    /// @param projection The stereo scene; goes at the back.
    /// @param extra_layers Layers above it, in order.
    [[nodiscard]] Expected<void> submit_projection_frame(Session &session, i64 display_time, XrEnvironmentBlendMode blend_mode, const ProjectionLayer &projection,
                                                         std::span<const Layer> extra_layers = {});

} // namespace SFT::XR
