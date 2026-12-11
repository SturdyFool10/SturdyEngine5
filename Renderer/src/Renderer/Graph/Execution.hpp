#pragma once

// Deciding, per execution, which nodes of a snapshot run, and running them (plans/render-graph-v2.md sections 6 and 7).
//
// The snapshot is the same for every execution until the graph is edited; what changes between executions is whether pipelines became ready and
// whether nodes failed. `RunSet::resolve` applies each node's missing-shader policy and propagates skips to the nodes that need the skipped output,
// without recompiling anything. `run_nodes` then executes the decided nodes in plan order and applies failure policies as nodes report errors.

#include <Renderer/Graph/Compiler.hpp>
#include <Renderer/Graph/PipelineService.hpp>

namespace SFT::Renderer::Graph {

    struct NodeDecision {
        enum class Kind : u8 {
            /// Runs with `pipelines` (the originals, fallbacks or previous variants).
            Run,
            /// Not run; its outputs are left as they were and dependents still run.
            PreserveOutput,
            /// Not run; its outputs are cleared to the node's clear value and dependents still run.
            ClearOutput,
            /// Not run this execution because a pipeline is missing; dependents that need the output are skipped.
            Skip,
            /// Left out of this execution to be reconsidered next time.
            Defer,
            /// Not run because a mandatory input comes from a node that did not run.
            SkippedDependency,
            /// Ran and failed (or its prepare failed).
            Failed,
        };
        Kind kind = Kind::Run;
        /// One entry per `decl.pipelines`, after policy.
        std::vector<PipelineKey> pipelines;
        std::string reason;
        /// A failure policy that skips dependents even where the input is optional.
        bool strict = false;
        /// Optional input pins whose producer did not run: the node sees them as unconnected.
        std::vector<std::string> disconnected_pins;

        [[nodiscard]] bool runs() const noexcept { return kind == Kind::Run; }
        /// Dependents may run on this node's outputs (its own output, kept or cleared).
        [[nodiscard]] bool provides_output() const noexcept { return kind == Kind::Run || kind == Kind::PreserveOutput || kind == Kind::ClearOutput; }
    };

    class RunSet {
      public:
        /// Applies missing-shader policies against `availability` (null: every pipeline counts as ready).
        [[nodiscard]] static RunSet resolve(const GraphSnapshot &snapshot, const PipelineAvailability *availability);

        [[nodiscard]] const NodeDecision &at(u32 node) const { return decisions_[node]; }
        [[nodiscard]] NodeDecision &at(u32 node) { return decisions_[node]; }
        [[nodiscard]] usize size() const noexcept { return decisions_.size(); }
        [[nodiscard]] u32 count(NodeDecision::Kind kind) const noexcept;

        /// Records that `node` failed (`strict`: dependents are skipped even through optional inputs) and re-evaluates the nodes after it.
        void mark_failed(const GraphSnapshot &snapshot, u32 node, std::string reason, bool strict);
        /// Re-evaluates one node against its producers' decisions; returns whether it still runs.
        bool revalidate(const GraphSnapshot &snapshot, u32 node);

      private:
        std::vector<NodeDecision> decisions_;
        /// Producer node per (consumer node, binding index); ~0u when none.
        std::vector<std::vector<u32>> producers_;
        friend class RunSetBuilder;
    };

    struct RunEnvironment {
        void *backend = nullptr;
        const PipelineService *service = nullptr;
        u64 execution_index = 0;
        u64 frame_index = 0;
        std::function<void(std::function<void()>)> defer_until_complete;
        /// Called with a node's resolved context just before / after its `execute` (the frame host bridges pins and blackboard semantics here).
        std::function<void(const PlannedNode &, ExecuteContext &)> before_node;
        std::function<void(const PlannedNode &, ExecuteContext &)> after_node;
    };

    struct RunReport {
        u32 ran = 0;
        u32 skipped = 0;
        u32 failed = 0;
        /// The execution could not continue (a node with `FailExecution` failed).
        bool execution_failed = false;
        std::string message;
        std::vector<Diagnostic> diagnostics;
    };

    /// Runs every node of the snapshot whose decision is `Run`, in plan order, building each node's `ExecuteContext` from its bindings.
    /// A failing node is handled by its failure policy; nodes that do not run are reported in `diagnostics`.
    /// `only` (optional) limits the run to those node indices (a queue segment); it must be in plan order.
    RunReport run_nodes(const GraphSnapshot &snapshot, RunSet &runs, const RunEnvironment &environment, std::span<const u32> only = {});

} // namespace SFT::Renderer::Graph
