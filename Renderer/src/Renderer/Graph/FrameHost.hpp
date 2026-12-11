#pragma once

// Running the node graph inside an engine frame (plans/render-graph-v2.md stage 12).
//
// The renderer builds each frame as passes in one RenderGraph, from a list of named features. `GraphFrameHost` is a feature that lowers the node
// graph's current snapshot into that same frame graph: any system (UI, particles, a plugin, the application) edits the shared GraphDefinition from
// anywhere and its passes run inside the frame, ordered and barriered together with the engine's own, with no separate submission. Nodes reach the
// frame through the `frame.texture` input node (scene color, scene depth, the output target, anything published on the blackboard) and, in their
// `execute`, through `LoweringContext::frame` (the renderer, camera, extents, `record_draw_items`, ...).
//
// ```cpp
// auto host = std::make_shared<Graph::GraphFrameHost>(definition);
// Graph::install_graph_feature(renderer, host, "node_graph", /*before*/ "tone_mapping");
// // from anywhere, any thread:
// auto rec = definition->record(); rec.add_node("frame.texture", "color", {{"frame_texture", "scene_color"}}); ...
// ```

#include <Renderer/FramePipeline.hpp>
#include <Renderer/Graph/KernelPipelines.hpp>
#include <Renderer/Graph/Lowering.hpp>

#include <deque>

namespace SFT::Renderer::Graph {

    /// Registers the nodes every frame host understands: `frame.texture` (config `frame_texture`: the name of a frame texture; one output pin
    /// `out`, external) and `frame.publish` (input `in`: replaces the named frame texture with it for the rest of the frame; a root, so it
    /// runs whenever its input could be produced). Called by the host for the registry the definition uses.
    void register_frame_nodes(NodeRegistry &registry);

    class GraphFrameHost {
      public:
        explicit GraphFrameHost(std::shared_ptr<GraphDefinition> definition, std::shared_ptr<PipelineService> pipelines = nullptr);
        ~GraphFrameHost();

        [[nodiscard]] const std::shared_ptr<GraphDefinition> &definition() const noexcept { return definition_; }
        [[nodiscard]] const std::shared_ptr<PipelineService> &pipelines() const noexcept { return pipelines_; }

        /// Makes a frame texture available to `frame.texture` nodes under `name`. The built-ins are "scene_color", "scene_depth" and "output";
        /// anything else can be added (a blackboard semantic, a texture a custom feature published).
        /// `publish` (optional) lets `frame.publish` nodes replace that frame texture for everything after the graph feature ("scene_color" is built in).
        void expose(std::string name, std::function<RenderGraphTextureHandle(FrameBuildContext &)> resolve,
                    std::function<void(FrameBuildContext &, RenderGraphTextureHandle)> publish = {});

        /// Makes a renderer texture (an off-screen target a UI tree draws into, an asset texture) available to `frame.texture` nodes under `name`.
        /// It is imported into each frame's graph in the shader-read state the renderer leaves such textures in; `texture` is asked every frame, so the
        /// handle can change (a resized target) or be empty (the node's users then do not run).
        void expose_renderer_texture(std::string name, std::function<TextureHandle()> texture);

        /// Declares the graph's passes for this frame. This is what the installed feature calls; it can also be called by hand from a feature.
        [[nodiscard]] Core::RendererResult build(FrameBuildContext &frame);

        /// Releases everything the host created on the device (per-frame objects, persistent and history resources). Call it while the renderer is
        /// still alive and idle; the destructor deliberately touches no GPU objects because the renderer may already have destroyed the device.
        /// The host can be used again afterwards (it recreates what it needs).
        void shutdown();

        /// The snapshot used by the last frame (null before the first).
        [[nodiscard]] std::shared_ptr<const GraphSnapshot> last_snapshot() const;
        /// Per-node outcome of the last frame: which ran and which were skipped (missing shader, dependency, failure) and why.
        [[nodiscard]] RunReport last_report() const;

      private:
        struct FrameRecord {
            ExecutionResources resources;
            std::unique_ptr<LoweringContext> context;
        };
        struct State;
        void retire(FrameRecord &record);

        std::shared_ptr<GraphDefinition> definition_;
        std::shared_ptr<PipelineService> pipelines_;
        std::unique_ptr<State> state_;
    };

    /// Adds the host to the renderer's frame pipeline as a feature named `name`, just before `before` (or at the end of the post stage when that
    /// feature does not exist). Returns false when the name is taken.
    bool install_graph_feature(Renderer &renderer, std::shared_ptr<GraphFrameHost> host, const std::string &name = "node_graph", const std::string &before = "tone_mapping");

} // namespace SFT::Renderer::Graph
