#pragma once

// The engine's own frame as a node graph (plans/render-graph-v2.md, "everything is a node").
//
// Every built-in frame feature (mesh skinning, atmosphere LUTs, instance culling, shadow maps, z-prepass, G-buffer, HiZ, lighting, reflections,
// screen-space GI, volumetric fog, depth of field, motion blur, anti-aliasing, bloom, colour grading, auto exposure, camera emulation, tone
// mapping, the UI overlay passes, ...) is available as a node type `engine.<feature>` whose pins are the frame textures and buffers the feature
// reads and produces (its *contract*, measured from the real passes by `FeatureContractProbeGpuTest`). `EngineFrameGraph` builds one node per
// feature in pipeline order, connects each reader to the nearest earlier writer of the same texture, and runs the frame through the node graph
// instead of the flat feature list. From then on every part is an ordinary node:
//
//  * replace one by registering your own node type under the same name (`engine.tone_mapping`) with the same pin names; connections survive;
//  * remove one (its consumers are rewired to what fed it);
//  * insert your own between two (read a pin, write a new texture, splice it into the consumers: `splice_after`);
//  * add nodes of any kind (compute, UI panels, ray tracing) anywhere in the frame; they share the frame's textures through pins;
//  * the features keep working exactly as before when nobody edits the graph (same order, same output).
//
// Textures travel as pin connections. A pin carries the frame blackboard's name for its texture (`PinDecl::semantic`): before a node runs, its
// connected inputs are published under those names (so a built-in feature downstream of your node reads your texture), and after it ran, its
// outputs are (a replacement node just writes its output pins). The frame is built in two stages (scene, post), so there are two definitions.

#include <set>

#include <Renderer/FramePipeline.hpp>
#include <Renderer/Graph/FrameHost.hpp>
#include <Renderer/Graph/UiNodes.hpp>

namespace SFT::Renderer::Graph {

    /// What one feature reads and produces on the frame's blackboard, by short semantic name (the name without "sturdy.render.").
    struct EngineFeatureContract {
        std::string name;
        std::vector<std::string> texture_reads, texture_writes, buffer_reads, buffer_writes;
    };

    /// The contract of a built-in feature. A feature the table does not know gets a conservative one: it reads the scene colour, depth and the
    /// output and writes the scene colour and the output (so what runs after it sees what it drew).
    [[nodiscard]] const EngineFeatureContract &engine_feature_contract(std::string_view feature);
    [[nodiscard]] bool engine_feature_is_known(std::string_view feature);
    /// Every built-in feature the table knows, in default pipeline order.
    [[nodiscard]] const std::vector<EngineFeatureContract> &engine_feature_contracts();
    /// The prefix the blackboard's names carry.
    inline constexpr std::string_view engine_semantic_prefix = "sturdy.render.";
    /// Adds the `sequence_in` (optional) / `sequence_out` pins that place a node in the order the frame's nodes run in. Every engine node has them; a
    /// node you put into the engine's frame declares them too (`EngineFrameGraph::insert_after` connects them).
    void add_sequence_pins(NodeDecl &decl);

    /// Registers `engine.<name>` for every feature the renderer's pipeline holds (built-in or added by the application) plus
    /// `engine.frame_inputs`, the node that makes everything the core published before a stage available as outputs.
    void register_engine_feature_nodes(NodeRegistry &registry, Renderer &renderer);

    /// Re-routes every consumer of `producer.producer_pin` to `inserted.out_pin` and feeds `inserted.in_pin` from the producer: puts `inserted` between
    /// the producer and everything that read it. Returns how many connections were moved.
    usize splice_after(GraphDefinition &definition, NodeId producer, std::string_view producer_pin, NodeId inserted, std::string_view in_pin, std::string_view out_pin);

    class EngineFrameGraph {
      public:
        explicit EngineFrameGraph(Renderer &renderer);
        ~EngineFrameGraph();
        EngineFrameGraph(const EngineFrameGraph &) = delete;
        EngineFrameGraph &operator=(const EngineFrameGraph &) = delete;

        /// Builds the default graph from the renderer's frame pipeline and makes the renderer run its frames through it.
        void install();
        /// Gives the frame back to the flat feature list.
        void uninstall();
        /// Releases the GPU objects the graph created (call while the renderer is alive and idle).
        void shutdown();
        /// Throws away edits and rebuilds the default graph from the pipeline's current features.
        void rebuild();
        /// Adds nodes for features that joined the pipeline since the graph was built (the engine's `world_ui`, an application's own), placed in the
        /// sequence where the pipeline holds them; existing nodes and your edits are left alone. Cheap when nothing changed.
        void sync_features();
        [[nodiscard]] bool installed() const noexcept { return installed_; }

        /// The scene-stage and post-stage graphs. Nodes can be added to either from any thread.
        [[nodiscard]] const std::shared_ptr<GraphDefinition> &scene() const noexcept { return scene_; }
        [[nodiscard]] const std::shared_ptr<GraphDefinition> &post() const noexcept { return post_; }
        [[nodiscard]] const std::shared_ptr<NodeRegistry> &registry() const noexcept { return registry_; }
        /// Names the UI layers `ui.layer` nodes draw (see UiNodes.hpp); `ui.layer` and `ui.world_panel` are registered here.
        [[nodiscard]] const std::shared_ptr<UiLayerSources> &ui_sources() const noexcept { return ui_sources_; }
        /// The node running a feature (`engine.<name>`) in whichever stage holds it.
        [[nodiscard]] std::optional<NodeId> node(std::string_view feature) const;
        [[nodiscard]] const std::shared_ptr<GraphDefinition> &definition_of(std::string_view feature) const;
        /// The `engine.frame_inputs` node of a stage.
        [[nodiscard]] std::optional<NodeId> frame_inputs(FrameStage stage) const;

        /// Replaces a feature's implementation with your node type: registers `type` as `engine.<feature>` (its `name()` must be that) and
        /// refreshes the node; connections to pins that still exist survive.
        bool replace_feature(std::string_view feature, std::shared_ptr<const NodeType> type);
        /// Removes a feature's node; what read its outputs is fed by whatever fed it.
        bool remove_feature(std::string_view feature);
        /// The same for any node of a stage (yours included): consumers of each output are reconnected to what fed the input of the same semantic.
        bool remove(NodeId node, FrameStage stage);
        /// Adds a node to a stage right after `anchor` in the sequence the engine nodes run in (so it runs between `anchor` and what follows).
        [[nodiscard]] std::expected<NodeId, GraphError> insert_after(NodeId anchor, FrameStage stage, std::string_view type, std::string name, PropertyBag config = {});

        [[nodiscard]] const std::shared_ptr<GraphFrameHost> &host(FrameStage stage) const noexcept { return stage == FrameStage::Scene ? scene_host_ : post_host_; }
        [[nodiscard]] const std::shared_ptr<PipelineService> &pipelines() const noexcept { return kernels_; }

      private:
        void build_stage(GraphDefinition &definition, FrameStage stage, const std::vector<FramePipeline::FeatureInfo> &features);

        Renderer *renderer_;
        std::shared_ptr<NodeRegistry> registry_;
        std::shared_ptr<UiLayerSources> ui_sources_;
        std::shared_ptr<GraphDefinition> scene_, post_;
        std::shared_ptr<PipelineService> kernels_;
        std::shared_ptr<GraphFrameHost> scene_host_, post_host_;
        bool installed_ = false;
        std::set<std::string> removed_;
    };

} // namespace SFT::Renderer::Graph
