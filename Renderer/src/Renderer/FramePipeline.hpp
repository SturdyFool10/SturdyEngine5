#pragma once

#include <Renderer/FrameUpload.hpp>
#include <Foundation/Foundation.hpp>

#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/RenderGraph.hpp>
#include <Renderer/RenderGraphModule.hpp>
#include <Renderer/DrawItems.hpp>
#include <Renderer/Scene.hpp>

/// The renderer's frame, as an ordered list of named features that anyone can rearrange.
///
/// Every stage of the post-scene half of a frame (motion blur, anti-aliasing, custom effect stages, bloom,
/// tone mapping, debug text, UI) is a `FrameFeature` registered in the renderer's `FramePipeline` under a
/// name. The engine's own features are registered exactly the way yours are, so anything the built-ins do,
/// a replacement can do:
///
/// ```cpp
/// FramePipeline &pipeline = renderer.frame_pipeline();
/// pipeline.replace("tone_mapping", [](FrameBuildContext &frame) {          // wholesale replacement
///     ...frame.graph.add_render_pass(...) reading SceneHdrColor, writing PresentationTarget...
///     return Core::RendererResult{};
/// });
/// pipeline.insert_after("bloom", "my_lens_flare", my_feature);               // add a stage
/// pipeline.set_enabled("motion_blur", false);                                // switch one off
/// pipeline.remove("effects_after_bloom");
/// ```
///
/// Features talk to each other through the render graph's *blackboard* (`RenderGraphSemantics`): each
/// documents which semantic textures it consumes and publishes, and a replacement honors the same
/// contract (tone mapping consumes `SceneHdrColor` and writes `PresentationTarget`, for instance).
namespace SFT::Renderer {

    class Renderer;

    /// Where in the frame a feature runs. `Scene` features run while the scene half of the frame is being declared
    /// (before the passes that depend on their output); `Post` features run once the scene's color and depth exist.
    /// A feature inserted next to another inherits its stage.
    enum class FrameStage : u8 {
        Scene,
        Post,
    };

    /// What a feature is given each frame.
    struct FrameBuildContext {
        Renderer &renderer;
        RenderGraph &graph;
        /// Semantic textures shared between features (`RenderGraphSemantics::*`).
        RenderGraphBlackboard &resources;
        /// Render and presentation extents, and helpers for sizing transient textures.
        RenderGraphModuleBuildContext &module;
        /// Everything the caller asked this frame to do.
        const RenderGraphSettings &settings;
        RHI::RhiDevice &device;
        /// Bind groups a feature creates for this frame only; the renderer frees them when the frame is
        /// done. Pass this to `Renderer::record_fullscreen_effect`.
        std::vector<RHI::BindGroupHandle> &transient_bind_groups;
        /// Format of the texture that reaches the display, and how it is encoded.
        RHI::Format output_format = RHI::Format::Undefined;
        bool hdr_output = false;
        Core::HdrColorSpaceMode hdr_color_space{};
        /// The output is a float off-screen target that takes linear, unclamped values (see `OffscreenRenderTargetDescription`).
        bool linear_output = false;
        /// True when the frame is only a UI overlay drawn straight onto the target (no scene, no tone
        /// mapping): the scene-side features have nothing to do.
        bool direct_overlay_presentation = false;
        /// The presentation target (swapchain or off-screen image) as a graph texture.
        RenderGraphTextureHandle final_output{};
        /// The frame's main command encoder. Uploads recorded here happen before the graph executes; a feature
        /// must not begin or end passes on it.
        RHI::CommandEncoder *encoder = nullptr;
        Core::RenderSurfaceHandle surface{};
        u32 frame_slot_index = 0;
        u64 frame_index = 0;
        /// Frame-transient GPU objects a feature creates for this frame only; the renderer frees them when the
        /// frame has finished on the GPU (with `transient_bind_groups`).
        TransientBuffers *transient_buffers = nullptr;
        /// Finished command buffers a feature may add (uploads recorded on an encoder of its own, so several features can record at the same
        /// time on worker threads). They are submitted before any pass of the graph, so what they upload is there when the passes run.
        /// The renderer owns them from the moment they are added.
        std::vector<RHI::CommandBufferHandle> *extra_command_buffers = nullptr;
        /// Formats of the deferred targets (G-buffer, scene color, depth) this frame.
        DeferredTargetFormats deferred_formats{};
        /// The frame's camera (view, projection, position, clip planes) and the lighting exposure the lighting pass
        /// applied to the scene color.
        CameraView camera{};
        f32 exposure = 1.0f;
        /// The frame camera's combined view-projection matrix, and the sample count of the raster targets.
        glm::mat4 view_projection{1.0f};
        RHI::SampleCount framebuffer_samples = RHI::SampleCount::X1;
        /// Render bundles a feature records for this frame only (see `Renderer::record_draw_items`).
        std::vector<RHI::RenderBundleHandle> *transient_render_bundles = nullptr;
        TextAtlasRetiredResources *retired_text_atlas_resources = nullptr;
        /// HDR output, or an overlay-only frame on a transparent surface: overlays draw into a linear intermediate that
        /// is encoded to the display and composited over the frame afterwards (see `add_overlay_passes`).
        bool overlay_display_transform = false;
        /// Reference-white level, in nits, the overlay composition uses on an HDR display.
        f32 overlay_reference_white_nits = 203.0f;
        /// What the first overlay clears the target to when the frame has no scene beneath it.
        RHI::ClearColor overlay_clear_color{};
        /// Internal state the engine's own features share. Opaque to everyone else.
        void *builtin = nullptr;
    };

    using FrameFeatureFn = std::function<Core::RendererResult(FrameBuildContext &)>;

    enum class FramePipelineErrorCode : u8 {
        DuplicateName,
        UnknownName,
        EmptyName,
    };

    struct FramePipelineError {
        FramePipelineErrorCode code = FramePipelineErrorCode::UnknownName;
        std::string message;
    };

    template <class Value>
    using FramePipelineExpected = std::expected<Value, FramePipelineError>;

    class FramePipeline {
      public:
        /// Appends a feature after every existing one.
        FramePipelineExpected<void> add(std::string name, FrameFeatureFn build, FrameStage stage = FrameStage::Post);
        /// Inserts a feature immediately before/after the named one.
        FramePipelineExpected<void> insert_before(std::string_view anchor, std::string name, FrameFeatureFn build);
        FramePipelineExpected<void> insert_after(std::string_view anchor, std::string name, FrameFeatureFn build);
        /// Swaps the implementation of a feature, keeping its place and enabled state.
        FramePipelineExpected<void> replace(std::string_view name, FrameFeatureFn build);
        FramePipelineExpected<void> remove(std::string_view name);
        /// A disabled feature stays in the list but is skipped.
        FramePipelineExpected<void> set_enabled(std::string_view name, bool enabled);
        /// Wraps a feature: `wrapper` receives the original implementation and decides whether/how to call
        /// it (run something before or after, run it twice, skip it conditionally).
        FramePipelineExpected<void> wrap(std::string_view name,
                                         std::function<Core::RendererResult(FrameBuildContext &, const FrameFeatureFn &)> wrapper);

        [[nodiscard]] bool contains(std::string_view name) const noexcept;
        [[nodiscard]] bool enabled(std::string_view name) const noexcept;
        /// Feature names in execution order.
        [[nodiscard]] std::vector<std::string> names() const;

        /// One feature as the pipeline holds it.
        struct FeatureInfo {
            std::string name;
            FrameStage stage = FrameStage::Post;
            bool enabled = true;
        };
        /// Every feature in execution order with its stage and whether it is enabled.
        [[nodiscard]] std::vector<FeatureInfo> describe() const;
        /// The current implementation of a feature (empty when there is none): what the node graph's `engine.<name>` nodes run.
        [[nodiscard]] FrameFeatureFn feature(std::string_view name) const;

        /// Runs every enabled feature in order, stopping at the first failure.
        [[nodiscard]] Core::RendererResult build(FrameBuildContext &context, FrameStage stage = FrameStage::Post) const;

      private:
        struct Entry {
            std::string name;
            FrameFeatureFn build;
            bool enabled = true;
            FrameStage stage = FrameStage::Post;
        };
        [[nodiscard]] Entry *find(std::string_view name) noexcept;
        [[nodiscard]] const Entry *find(std::string_view name) const noexcept;

        std::vector<Entry> entries_;
    };

} // namespace SFT::Renderer
