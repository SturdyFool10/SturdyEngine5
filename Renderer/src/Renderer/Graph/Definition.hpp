#pragma once

// The mutable half of the node render graph: node types (the extension point), the registry that names them, the GraphDefinition applications and
// engine systems edit from any thread, and the GraphRecorder through which a system contributes a batch of edits without holding a global lock.
// Compilation reads a consistent copy (`GraphDefinition::view`) and produces an immutable GraphSnapshot (Compiler.hpp); edits never touch a snapshot.

#include <Renderer/Graph/Types.hpp>

#include <Async/Async.hpp>

#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>

namespace SFT::Renderer::Graph {

    class PipelineService;
    class GraphDefinition;

    struct NodeError {
        enum class Code : u8 { Failed, ShaderUnavailable, AllocationFailed, Unsupported, InvalidInput };
        Code code = Code::Failed;
        std::string message;
    };
    using NodeResult = std::expected<void, NodeError>;

    /// One pin as the node sees it when it runs.
    struct ResolvedPin {
        std::string name;
        PinDirection direction = PinDirection::Input;
        bool connected = false;
        /// Index into the snapshot's resource table; ~0u when not connected / not backed by a resource.
        u32 resource = ~0u;
        /// Version of the resource this pin reads or produces (in-place updates produce a new version of one allocation).
        u32 version = 0;
        /// A temporal input reads the producer's output from this many executions ago (0 = this execution).
        u32 history_age = 0;
        AccessKind access = AccessKind::SampledRead;
        ResourceDesc desc{};
    };

    /// What `NodeType::execute` is handed. The graph is infrastructure: the node does whatever the backend context lets it (declare passes into
    /// a RenderGraph, record commands, run CPU work) and reads its pins and configuration here.
    class ExecuteContext {
      public:
        std::string_view node_path;
        const PropertyBag *config = nullptr;
        std::span<const ResolvedPin> pins;
        /// Pipelines the node asked for, after the missing-shader policy was applied (the original, its fallback, or the previous variant).
        std::span<const PipelineKey> pipelines;
        /// Backend-specific state (the lowering's RenderGraph, an encoder, a device); nodes that know their backend downcast it.
        void *backend = nullptr;
        /// The pipeline service this execution uses (null when none): `get(pipelines[i])` returns the pipeline object behind a ready key.
        const PipelineService *service = nullptr;
        u64 execution_index = 0;
        u64 frame_index = 0;
        /// Runs `fn` once the GPU work of this execution has completed (release a staging buffer, recycle a pooled target).
        std::function<void(std::function<void()>)> defer_until_complete;

        [[nodiscard]] const ResolvedPin *pin(std::string_view name) const noexcept {
            for (const ResolvedPin &p : pins) {
                if (p.name == name) return &p;
            }
            return nullptr;
        }
        [[nodiscard]] bool is_connected(std::string_view name) const noexcept {
            const ResolvedPin *p = pin(name);
            return p != nullptr && p->connected;
        }
        template <typename T>
        [[nodiscard]] T *backend_as() const noexcept {
            return static_cast<T *>(backend);
        }
    };

    /// What `NodeType::prepare` is handed: the place to request pipelines and precompute, off the render thread.
    struct PrepareContext {
        std::string_view node_path;
        const PropertyBag *config = nullptr;
        PipelineService *pipelines = nullptr;
    };

    /// A kind of node. Subclass it (or use `FunctionNodeType`), register it in a `NodeRegistry`, and the compiler, scheduler and serializer all work
    /// with it; no core change is needed for a new technique. Instances are immutable and shared between nodes, graphs and snapshots.
    class NodeType {
      public:
        virtual ~NodeType() = default;
        [[nodiscard]] virtual std::string_view name() const noexcept = 0;
        /// Declares pins and requirements for `config`. Called again whenever the configuration changes (dynamic resource requirements).
        virtual void describe(NodeDecl &decl, const PropertyBag &config) const = 0;
        /// Runs off the render thread before the node first executes: request pipelines, build CPU data. A failure invalidates the node.
        virtual NodeResult prepare(PrepareContext &, const PropertyBag &) const { return {}; }
        /// Declares/records the node's work for one execution.
        virtual NodeResult execute(ExecuteContext &context) const = 0;
    };

    /// A node type written as lambdas.
    class FunctionNodeType final : public NodeType {
      public:
        using DescribeFn = std::function<void(NodeDecl &, const PropertyBag &)>;
        using ExecuteFn = std::function<NodeResult(ExecuteContext &)>;
        using PrepareFn = std::function<NodeResult(PrepareContext &, const PropertyBag &)>;

        FunctionNodeType(std::string name, DescribeFn describe, ExecuteFn execute = {}, PrepareFn prepare = {})
            : name_(std::move(name)), describe_(std::move(describe)), execute_(std::move(execute)), prepare_(std::move(prepare)) {}

        [[nodiscard]] std::string_view name() const noexcept override { return name_; }
        void describe(NodeDecl &decl, const PropertyBag &config) const override {
            if (describe_) describe_(decl, config);
        }
        NodeResult prepare(PrepareContext &context, const PropertyBag &config) const override { return prepare_ ? prepare_(context, config) : NodeResult{}; }
        NodeResult execute(ExecuteContext &context) const override { return execute_ ? execute_(context) : NodeResult{}; }

      private:
        std::string name_;
        DescribeFn describe_;
        ExecuteFn execute_;
        PrepareFn prepare_;
    };

    /// Names node types. Registering a name that exists replaces it, so an application can swap a built-in node for its own implementation;
    /// nodes already in a definition pick the replacement up with `GraphDefinition::refresh_node_types`.
    class NodeRegistry {
      public:
        void register_type(std::shared_ptr<const NodeType> type);
        bool unregister_type(std::string_view name);
        [[nodiscard]] std::shared_ptr<const NodeType> find(std::string_view name) const;
        [[nodiscard]] std::vector<std::string> names() const;

      private:
        mutable Async::Mutex<std::unordered_map<std::string, std::shared_ptr<const NodeType>>> types_;
    };

    // ---- inspection copies -----------------------------------------------------------------------------------------------------------

    /// A subgraph node exposes one pin of an inner node as one of its own.
    struct SubgraphExposure {
        std::string outer_pin;
        PinDirection direction = PinDirection::Input;
        std::string inner_node;
        std::string inner_pin;
    };

    struct NodeInfo {
        NodeId id{};
        std::string type;
        std::string name;
        std::shared_ptr<const PropertyBag> config;
        std::shared_ptr<const NodeType> node_type;
        NodeDecl decl;
        u64 revision = 0;
        std::map<std::string, std::string> metadata;
        /// The node is removed from the definition once a submitted snapshot contained it (fire and forget).
        bool one_shot = false;
        /// A root keeps the node (and everything it needs) alive in the compiled plan.
        bool root = false;
        std::shared_ptr<const GraphDefinition> subgraph;
        std::vector<SubgraphExposure> exposures;
    };

    struct EdgeInfo {
        EdgeId id{};
        NodeId from{};
        std::string from_pin;
        NodeId to{};
        std::string to_pin;
        /// 0: an ordinary dependency within the execution. N > 0: reads the output of N executions ago (an explicit feedback edge).
        u32 temporal_frames = 0;
    };

    /// A consistent copy of a definition, taken under its lock; what the compiler works from.
    struct GraphView {
        std::vector<NodeInfo> nodes;
        std::vector<EdgeInfo> edges;
        u64 revision = 0;
    };

    struct ConnectOptions {
        u32 temporal_frames = 0;
    };

    /// What re-declaring a node's pins did to its connections.
    struct RedeclareResult {
        std::vector<EdgeInfo> dropped;
    };

    // ---- recorder --------------------------------------------------------------------------------------------------------------------

    /// A node handle inside a recorder: either an existing node or one this recorder is about to add.
    struct NodeRef {
        NodeId existing{};
        u32 local = ~0u;
        NodeRef() = default;
        NodeRef(NodeId id) : existing(id) {}
        [[nodiscard]] static NodeRef pending(u32 local_index) {
            NodeRef r;
            r.local = local_index;
            return r;
        }
    };

    struct CommitResult {
        /// Real ids of the nodes the recorder added, by the order of `add_node` calls.
        std::vector<NodeId> added;
        /// Operations that could not be applied (unknown type, removed target, ...); the rest were applied.
        std::vector<GraphError> errors;
    };

    /// A batch of edits one system records on its own thread and then merges with a single short lock. Recording touches no shared state.
    class GraphRecorder {
      public:
        NodeRef add_node(std::string type, std::string name, PropertyBag config = {});
        void remove_node(NodeRef node);
        void connect(NodeRef from, std::string from_pin, NodeRef to, std::string to_pin, ConnectOptions options = {});
        void set_property(NodeRef node, std::string key, PropertyValue value);
        void set_root(NodeRef node, bool root = true);
        void set_one_shot(NodeRef node, bool one_shot = true);
        void set_metadata(NodeRef node, std::string key, std::string value);
        [[nodiscard]] usize size() const noexcept { return operations_.size(); }
        /// Applies everything to the definition (one lock). The recorder is empty afterwards and can be reused.
        CommitResult commit();

      private:
        friend class GraphDefinition;
        explicit GraphRecorder(GraphDefinition &definition) : definition_(&definition) {}

        struct AddNode { std::string type, name; PropertyBag config; };
        struct RemoveNode { NodeRef node; };
        struct Connect { NodeRef from; std::string from_pin; NodeRef to; std::string to_pin; ConnectOptions options; };
        struct SetProperty { NodeRef node; std::string key; PropertyValue value; };
        struct SetRoot { NodeRef node; bool value; };
        struct SetOneShot { NodeRef node; bool value; };
        struct SetMetadata { NodeRef node; std::string key, value; };
        using Operation = std::variant<AddNode, RemoveNode, Connect, SetProperty, SetRoot, SetOneShot, SetMetadata>;

        GraphDefinition *definition_ = nullptr;
        std::vector<Operation> operations_;
        u32 added_ = 0;
    };

    // ---- the definition --------------------------------------------------------------------------------------------------------------

    /// The graph an application builds: nodes with typed pins, connections that order and feed them. Every method is safe to call from any
    /// thread. Editing never invalidates a compiled snapshot or work already submitted from one.
    class GraphDefinition {
      public:
        explicit GraphDefinition(std::shared_ptr<NodeRegistry> registry = std::make_shared<NodeRegistry>());
        GraphDefinition(const GraphDefinition &) = delete;
        GraphDefinition &operator=(const GraphDefinition &) = delete;

        [[nodiscard]] const std::shared_ptr<NodeRegistry> &registry() const noexcept { return registry_; }

        // -- nodes
        [[nodiscard]] std::expected<NodeId, GraphError> add_node(std::string_view type, std::string name, PropertyBag config = {});
        /// A node that runs another definition: its exposed pins are the inner nodes' pins. Inlined when compiled.
        [[nodiscard]] std::expected<NodeId, GraphError> add_subgraph(std::string name, std::shared_ptr<const GraphDefinition> inner,
                                                                      std::vector<SubgraphExposure> exposures);
        std::expected<RedeclareResult, GraphError> remove_node(NodeId node);
        /// Replaces the configuration and re-declares the pins; connections to pins that still exist (with a compatible type) survive.
        std::expected<RedeclareResult, GraphError> set_config(NodeId node, PropertyBag config);
        std::expected<RedeclareResult, GraphError> set_property(NodeId node, std::string key, PropertyValue value);
        /// Swaps a node's implementation for another registered type (keeps name, config and every connection that still fits).
        std::expected<RedeclareResult, GraphError> change_node_type(NodeId node, std::string_view type);
        /// Re-resolves every node's type from the registry (after `register_type` replaced one) and re-declares pins. Returns the nodes affected.
        std::vector<NodeId> refresh_node_types();
        void set_root(NodeId node, bool root = true);
        void set_one_shot(NodeId node, bool one_shot = true);
        void set_metadata(NodeId node, std::string key, std::string value);
        /// Marks a node as changed without editing it (its type reads external state), so incremental compilation re-plans it.
        void touch(NodeId node);

        // -- connections
        [[nodiscard]] std::expected<EdgeId, GraphError> connect(NodeId from, std::string_view from_pin, NodeId to, std::string_view to_pin, ConnectOptions options = {});
        std::expected<void, GraphError> disconnect(EdgeId edge);
        /// Disconnects whatever feeds `to.to_pin` (a single-driver input) and connects `from.from_pin` instead.
        [[nodiscard]] std::expected<EdgeId, GraphError> reconnect(NodeId from, std::string_view from_pin, NodeId to, std::string_view to_pin, ConnectOptions options = {});
        /// Whether connecting `from` -> `to` (same-execution) would close a cycle. Editors use it to refuse such a link up front.
        [[nodiscard]] bool would_cycle(NodeId from, NodeId to) const;

        // -- inspection
        [[nodiscard]] std::optional<NodeInfo> node(NodeId id) const;
        [[nodiscard]] std::optional<NodeId> find_node(std::string_view name) const;
        [[nodiscard]] std::vector<NodeInfo> nodes() const;
        [[nodiscard]] std::vector<EdgeInfo> edges() const;
        [[nodiscard]] std::vector<EdgeInfo> edges_of(NodeId node) const;
        [[nodiscard]] GraphView view() const;
        [[nodiscard]] u64 revision() const;
        [[nodiscard]] usize node_count() const;

        /// A copy sharing node types and configurations, with the same names and connections (new ids).
        [[nodiscard]] std::shared_ptr<GraphDefinition> clone() const;

        /// Removes the one-shot nodes the given snapshot-time view contained; returns how many. Called by the scheduler after a successful submit.
        usize remove_one_shot(std::span<const NodeId> nodes);

        [[nodiscard]] GraphRecorder record() { return GraphRecorder(*this); }

      private:
        friend class GraphRecorder;

        struct NodeData {
            u32 generation = 0;
            bool alive = false;
            std::string type_name;
            std::string name;
            std::shared_ptr<const PropertyBag> config;
            std::shared_ptr<const NodeType> type;
            NodeDecl decl;
            u64 revision = 0;
            std::map<std::string, std::string> metadata;
            bool one_shot = false;
            bool root = false;
            std::shared_ptr<const GraphDefinition> subgraph;
            std::vector<SubgraphExposure> exposures;
        };
        struct EdgeData {
            u32 generation = 0;
            bool alive = false;
            NodeId from{};
            std::string from_pin;
            NodeId to{};
            std::string to_pin;
            u32 temporal_frames = 0;
        };
        struct State {
            std::vector<NodeData> nodes;
            std::vector<EdgeData> edges;
            std::vector<u32> free_nodes;
            std::vector<u32> free_edges;
            u64 revision = 1;
        };

        // Lock-held helpers (state is the locked value).
        static NodeData *live(State &state, NodeId id);
        static const NodeData *live(const State &state, NodeId id);
        static std::expected<NodeId, GraphError> add_node_locked(State &state, const NodeRegistry &registry, std::string_view type, std::string name, PropertyBag config);
        static std::expected<EdgeId, GraphError> connect_locked(State &state, NodeId from, std::string_view from_pin, NodeId to, std::string_view to_pin, ConnectOptions options);
        static void remove_edge_locked(State &state, u32 index);
        static RedeclareResult redeclare_locked(State &state, u32 node_index);
        static RedeclareResult remove_node_locked(State &state, NodeId id);
        static RedeclareResult set_config_locked(State &state, u32 node_index, PropertyBag config);
        static NodeInfo make_info(const State &state, u32 index);
        static bool pin_types_compatible(const PinDecl &out, const PinDecl &in) noexcept;
        static void declare_node(NodeData &node);

        std::shared_ptr<NodeRegistry> registry_;
        mutable Async::Mutex<State> state_;
    };

} // namespace SFT::Renderer::Graph
