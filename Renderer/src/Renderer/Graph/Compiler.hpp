#pragma once

// The immutable half of the node render graph: `compile` turns a GraphDefinition into a GraphSnapshot, the plan everything downstream consumes
// (order, levels, resource lifetimes and alias groups, queue assignment, barrier and cross-queue sync plan, diagnostics). Pure CPU. A snapshot never
// changes after it is built, so any number of executions can hold one while the definition keeps being edited. Compilation is incremental: nodes whose
// structural key is unchanged since the previous snapshot reuse their per-node analysis, and an unchanged graph returns the previous snapshot itself.

#include <Renderer/Graph/Definition.hpp>

#include <set>
#include <unordered_map>

namespace SFT::Renderer::Graph {

    /// What the backend can do; read by validation and scheduling.
    struct Capabilities {
        bool async_compute = false;
        bool transfer_queue = false;
        bool timeline_semaphores = true;
        /// Named features ("ray_tracing", "mesh_shaders", "bindless", "variable_rate_shading", ...). Open set: new capabilities need no core change.
        std::set<UString> features;

        [[nodiscard]] bool supports(const ustr &feature) const { return features.contains(UString{feature}); }
        [[nodiscard]] u64 hash() const noexcept {
            u64 h = hash_combine(async_compute ? 1u : 0u, transfer_queue ? 2u : 0u);
            h = hash_combine(h, timeline_semaphores ? 3u : 0u);
            for (const UString &f : features) h = hash_combine(h, hash_string(f.cpp_string_view()));
            return h;
        }
    };

    struct CompileOptions {
        Capabilities capabilities;
        /// Values for `TextureResource::size_source` (window size, render resolution, shadow resolution, ...).
        std::map<UString, RHI::Extent3D> sizes;
        /// When not empty, only these nodes (and what they need) are compiled as roots: execute one part of the graph.
        std::vector<NodeId> only_roots;
        bool alias_resources = true;
        /// Let `Any` compute nodes move to the async compute queue when it can run beside graphics work.
        bool auto_async_compute = true;
    };

    enum class NodeState : u8 {
        Planned,
        /// Valid but nothing live depends on it.
        Culled,
        /// Has an error, or a mandatory input comes from an invalid node; never scheduled.
        Invalid,
    };

    struct PlannedBinding {
        UString pin;
        PinDirection direction = PinDirection::Input;
        bool connected = false;
        u32 resource = ~0u;
        u32 version = 0;
        u32 history_age = 0;
        AccessKind access = AccessKind::SampledRead;
    };

    struct PlannedNode {
        /// Index in the snapshot's node table (stable for the snapshot; the table includes culled and invalid nodes).
        u32 index = 0;
        /// The node in the definition; empty for nodes inlined from a subgraph.
        NodeId source{};
        /// "name" or "subgraph/inner" for inlined nodes.
        UString path;
        UString type;
        std::shared_ptr<const NodeType> node_type;
        std::shared_ptr<const PropertyBag> config;
        NodeDecl decl;
        NodeState state = NodeState::Planned;
        bool one_shot = false;
        /// Position in the execution order; ~0u when not scheduled.
        u32 order = ~0u;
        u32 level = 0;
        RHI::QueueClass queue = RHI::QueueClass::Graphics;
        /// False for CPU-only nodes (no queue involved).
        bool uses_queue = true;
        bool async_queue = false;
        std::vector<PlannedBinding> bindings;
        /// Nodes (indices) that must complete first: data dependencies plus the anti-dependencies that protect in-place updates.
        std::vector<u32> dependencies;
        u64 key = 0;
    };

    struct PlannedResource {
        u32 index = 0;
        UString name;
        ResourceDesc desc;
        /// The node that produces it (first version); ~0u for none.
        u32 producer = ~0u;
        /// Positions in the execution order of the first and last node touching it.
        i32 first_use = -1;
        i32 last_use = -1;
        /// Number of in-place versions (>= 1).
        u32 versions = 1;
        /// Copies kept for temporal reads: `history_depth + 1`.
        u32 history_slots = 1;
        bool exported = false;
        /// ~0u when the resource has its own memory.
        u32 alias_group = ~0u;
        std::vector<u32> users;
    };

    /// Resources that share one allocation (their lifetimes are ordered by dependencies, not merely by position).
    struct AliasGroup {
        u32 index = 0;
        ResourceDesc desc;
        std::vector<u32> resources;
        u64 bytes = 0;
    };

    enum class Hazard : u8 { ReadAfterWrite, WriteAfterRead, WriteAfterWrite, LayoutChange };

    struct PlannedBarrier {
        u32 resource = 0;
        u32 src_node = ~0u;
        u32 dst_node = 0;
        AccessKind src_access = AccessKind::Token;
        AccessKind dst_access = AccessKind::Token;
        Hazard hazard = Hazard::ReadAfterWrite;
        /// Source and destination run on different queues: the lowering uses the queue sync instead of an in-queue barrier (plus an ownership
        /// transfer where the resource is exclusive to one queue family).
        bool cross_queue = false;
    };

    /// One cross-queue dependency: the waiting queue waits until the signalling queue's timeline reaches `value`, which the signalling node sets.
    struct QueueSync {
        u32 signal_node = 0;
        u32 wait_node = 0;
        RHI::QueueClass signal_queue = RHI::QueueClass::Graphics;
        RHI::QueueClass wait_queue = RHI::QueueClass::Graphics;
        u64 value = 0;
    };

    struct CompileStats {
        u32 nodes = 0;
        u32 scheduled = 0;
        u32 culled = 0;
        u32 invalid = 0;
        /// Nodes whose per-node analysis came from the previous snapshot / was done again.
        u32 reused_nodes = 0;
        u32 recompiled_nodes = 0;
        u32 levels = 0;
        u32 alias_groups = 0;
        u64 bytes_without_aliasing = 0;
        u64 bytes_with_aliasing = 0;
        u32 barriers = 0;
        u32 queue_syncs = 0;
        u32 async_nodes = 0;
        /// The whole input was identical to the previous snapshot's, which was returned as is.
        bool unchanged = false;
    };

    class GraphSnapshot {
      public:
        [[nodiscard]] const std::vector<PlannedNode> &nodes() const noexcept { return nodes_; }
        /// Scheduled node indices in execution order.
        [[nodiscard]] const std::vector<u32> &order() const noexcept { return order_; }
        /// Scheduled node indices grouped by level; nodes of one level have no dependency on each other.
        [[nodiscard]] const std::vector<std::vector<u32>> &levels() const noexcept { return levels_; }
        [[nodiscard]] const std::vector<PlannedResource> &resources() const noexcept { return resources_; }
        [[nodiscard]] const std::vector<AliasGroup> &alias_groups() const noexcept { return alias_groups_; }
        [[nodiscard]] const std::vector<PlannedBarrier> &barriers() const noexcept { return barriers_; }
        [[nodiscard]] const std::vector<QueueSync> &syncs() const noexcept { return syncs_; }
        /// Scheduled nodes per queue, in submission order.
        [[nodiscard]] const std::vector<u32> &queue_batch(RHI::QueueClass queue) const noexcept {
            return batches_[static_cast<usize>(queue) < batches_.size() ? static_cast<usize>(queue) : 0];
        }
        [[nodiscard]] const std::vector<Diagnostic> &diagnostics() const noexcept { return diagnostics_; }
        [[nodiscard]] bool has_errors() const noexcept;
        [[nodiscard]] const CompileStats &stats() const noexcept { return stats_; }
        [[nodiscard]] u64 plan_hash() const noexcept { return plan_hash_; }
        [[nodiscard]] u64 definition_revision() const noexcept { return definition_revision_; }
        [[nodiscard]] const PlannedNode *find(const ustr &path) const noexcept;
        /// Definition nodes that were one-shot and are part of this plan (the scheduler removes them after submitting).
        [[nodiscard]] std::vector<NodeId> one_shot_sources() const;
        /// The dependency edges as (producer, consumer) node-index pairs, for tools.
        [[nodiscard]] std::vector<std::pair<u32, u32>> dependency_edges() const;
        /// A readable multi-line dump of the plan (order, levels, queues, resources, aliases, syncs, diagnostics).
        [[nodiscard]] UString describe() const;
        /// Graphviz of the scheduled graph.
        [[nodiscard]] UString to_dot() const;

      private:
        friend class GraphCompiler;
        struct CachedAnalysis {
            u64 key = 0;
            std::vector<Diagnostic> diagnostics;
        };

        std::vector<PlannedNode> nodes_;
        std::vector<u32> order_;
        std::vector<std::vector<u32>> levels_;
        std::vector<PlannedResource> resources_;
        std::vector<AliasGroup> alias_groups_;
        std::vector<PlannedBarrier> barriers_;
        std::vector<QueueSync> syncs_;
        std::vector<std::vector<u32>> batches_;
        std::vector<Diagnostic> diagnostics_;
        CompileStats stats_;
        u64 plan_hash_ = 0;
        u64 input_hash_ = 0;
        u64 definition_revision_ = 0;
        std::unordered_map<UString, CachedAnalysis> cache_;
    };

    class GraphCompiler {
      public:
        /// Compiles `definition`. Never fails as a whole: problems are diagnostics, and only the affected nodes (and what mandatorily depends on
        /// them) are left out of the plan. Pass the previous snapshot to compile incrementally.
        [[nodiscard]] static std::shared_ptr<const GraphSnapshot> compile(const GraphDefinition &definition, const CompileOptions &options = {},
                                                                          const std::shared_ptr<const GraphSnapshot> &previous = nullptr);

      private:
        /// One compilation; defined in Compiler.cpp, where each pipeline phase is a method.
        class Session;
    };

} // namespace SFT::Renderer::Graph
