#include <Renderer/Graph/Execution.hpp>

#include <algorithm>
#include <map>

namespace SFT::Renderer::Graph {

    class RunSetBuilder {
      public:
        static RunSet build(const GraphSnapshot &snapshot, const PipelineAvailability *availability) {
            RunSet set;
            const auto &nodes = snapshot.nodes();
            set.decisions_.assign(nodes.size(), NodeDecision{});
            set.producers_.assign(nodes.size(), {});

            // Who wrote each (resource, version).
            std::map<std::pair<u32, u32>, u32> writer;
            for (const u32 n : snapshot.order()) {
                for (const PlannedBinding &b : nodes[n].bindings) {
                    if (b.direction == PinDirection::Output && b.resource != ~0u) writer[{b.resource, b.version}] = n;
                }
            }
            for (const u32 n : snapshot.order()) {
                const PlannedNode &node = nodes[n];
                auto &producers = set.producers_[n];
                producers.assign(node.bindings.size(), ~0u);
                for (usize i = 0; i < node.bindings.size(); ++i) {
                    const PlannedBinding &b = node.bindings[i];
                    if (b.direction != PinDirection::Input || !b.connected || b.resource == ~0u || b.history_age != 0) continue;
                    if (const auto it = writer.find({b.resource, b.version}); it != writer.end()) producers[i] = it->second;
                }
            }

            for (const u32 n : snapshot.order()) {
                const PlannedNode &node = nodes[n];
                NodeDecision &d = set.decisions_[n];
                // Missing-shader policy.
                for (const PipelineRequirement &req : node.decl.pipelines) {
                    if (availability == nullptr || availability->is_ready(req.key)) {
                        d.pipelines.push_back(req.key);
                        continue;
                    }
                    switch (node.decl.missing_shader) {
                        case MissingShaderPolicy::UseFallback:
                            if (req.fallback.hash != 0 && (availability == nullptr || availability->is_ready(req.fallback))) {
                                d.pipelines.push_back(req.fallback);
                                continue;
                            }
                            d.kind = NodeDecision::Kind::Skip;
                            d.reason = "pipeline '" + req.key.label + "' is not ready and its fallback is not either";
                            break;
                        case MissingShaderPolicy::UsePrevious:
                            if (const auto previous = availability->previous(req.logical_name); previous && availability->is_ready(*previous)) {
                                d.pipelines.push_back(*previous);
                                continue;
                            }
                            d.kind = NodeDecision::Kind::Skip;
                            d.reason = "pipeline '" + req.key.label + "' is not ready and there is no earlier variant";
                            break;
                        case MissingShaderPolicy::PreserveOutput:
                            d.kind = NodeDecision::Kind::PreserveOutput;
                            d.reason = "pipeline '" + req.key.label + "' is not ready: output preserved";
                            break;
                        case MissingShaderPolicy::ClearOutput:
                            d.kind = NodeDecision::Kind::ClearOutput;
                            d.reason = "pipeline '" + req.key.label + "' is not ready: output cleared";
                            break;
                        case MissingShaderPolicy::Defer:
                            d.kind = NodeDecision::Kind::Defer;
                            d.reason = "pipeline '" + req.key.label + "' is not ready: deferred";
                            break;
                        case MissingShaderPolicy::Skip:
                            d.kind = NodeDecision::Kind::Skip;
                            d.reason = "pipeline '" + req.key.label + "' is not ready";
                            break;
                    }
                    break;
                }
                if (d.kind == NodeDecision::Kind::Run) (void)set.revalidate(snapshot, n);
            }
            return set;
        }
    };

    // The dependency check shared by resolution and failure handling lives on RunSet so it can see the producer table.
    bool RunSet::revalidate(const GraphSnapshot &snapshot, u32 node) {
        NodeDecision &d = decisions_[node];
        if (d.kind != NodeDecision::Kind::Run) return false;
        const PlannedNode &p = snapshot.nodes()[node];
        d.disconnected_pins.clear();
        for (usize i = 0; i < p.bindings.size(); ++i) {
            const u32 producer = producers_[node][i];
            if (producer == ~0u) continue;
            const NodeDecision &pd = decisions_[producer];
            if (pd.provides_output()) continue;
            const PinDecl *pin = p.decl.find_pin(p.bindings[i].pin, PinDirection::Input);
            const bool optional = pin != nullptr && pin->optional;
            if (optional && !pd.strict) {
                d.disconnected_pins.push_back(p.bindings[i].pin);
                continue;
            }
            d.kind = NodeDecision::Kind::SkippedDependency;
            d.reason = "'" + snapshot.nodes()[producer].path + "' did not run and '" + p.bindings[i].pin + "' needs its output";
            return false;
        }
        return true;
    }

    RunSet RunSet::resolve(const GraphSnapshot &snapshot, const PipelineAvailability *availability) { return RunSetBuilder::build(snapshot, availability); }

    u32 RunSet::count(NodeDecision::Kind kind) const noexcept {
        u32 n = 0;
        for (const NodeDecision &d : decisions_) n += d.kind == kind ? 1 : 0;
        return n;
    }

    void RunSet::mark_failed(const GraphSnapshot &snapshot, u32 node, std::string reason, bool strict) {
        NodeDecision &d = decisions_[node];
        d.kind = NodeDecision::Kind::Failed;
        d.reason = std::move(reason);
        d.strict = strict;
        // Later nodes (plan order) that consumed the output may no longer run.
        bool after = false;
        for (const u32 n : snapshot.order()) {
            if (n == node) {
                after = true;
                continue;
            }
            if (after) (void)revalidate(snapshot, n);
        }
    }

    RunReport run_nodes(const GraphSnapshot &snapshot, RunSet &runs, const RunEnvironment &environment, std::span<const u32> only) {
        RunReport report;
        std::vector<ResolvedPin> pins;
        std::vector<PipelineKey> keys;
        const std::span<const u32> sequence = only.empty() ? std::span<const u32>(snapshot.order()) : only;
        for (const u32 n : sequence) {
            const PlannedNode &node = snapshot.nodes()[n];
            // A producer earlier in this run may have failed since resolution.
            if (runs.at(n).kind == NodeDecision::Kind::Run) (void)runs.revalidate(snapshot, n);
            const NodeDecision &decision = runs.at(n);
            if (!decision.runs()) {
                ++report.skipped;
                report.diagnostics.push_back(Diagnostic{decision.kind == NodeDecision::Kind::Failed ? Severity::Error : Severity::Warning, "node-not-run", node.path, {}, decision.reason});
                continue;
            }
            pins.clear();
            for (const PlannedBinding &b : node.bindings) {
                ResolvedPin pin;
                pin.name = b.pin;
                pin.direction = b.direction;
                pin.connected = b.connected && std::ranges::find(decision.disconnected_pins, b.pin) == decision.disconnected_pins.end();
                pin.resource = pin.connected ? b.resource : ~0u;
                pin.version = b.version;
                pin.history_age = b.history_age;
                pin.access = b.access;
                if (b.resource != ~0u && pin.connected) pin.desc = snapshot.resources()[b.resource].desc;
                pins.push_back(std::move(pin));
            }
            keys = decision.pipelines;
            ExecuteContext context;
            context.node_path = node.path;
            context.config = node.config.get();
            context.pins = pins;
            context.pipelines = keys;
            context.backend = environment.backend;
            context.service = environment.service;
            context.execution_index = environment.execution_index;
            context.frame_index = environment.frame_index;
            context.defer_until_complete = environment.defer_until_complete;
            NodeResult result;
            try {
                if (environment.before_node) environment.before_node(node, context);
                result = node.node_type ? node.node_type->execute(context) : NodeResult{};
                if (result && environment.after_node) environment.after_node(node, context);
            } catch (const std::exception &e) {
                result = std::unexpected(NodeError{NodeError::Code::Failed, std::string("exception: ") + e.what()});
            }
            if (result) {
                ++report.ran;
                continue;
            }
            ++report.failed;
            const std::string message = result.error().message;
            report.diagnostics.push_back(Diagnostic{Severity::Error, "node-failed", node.path, {}, message});
            switch (node.decl.failure) {
                case FailurePolicy::FailExecution:
                    runs.mark_failed(snapshot, n, message, true);
                    report.execution_failed = true;
                    report.message = "node '" + node.path + "' failed: " + message;
                    return report;
                case FailurePolicy::SkipNode: runs.mark_failed(snapshot, n, message, true); break;
                case FailurePolicy::OptionalEffect: runs.mark_failed(snapshot, n, message, false); break;
            }
        }
        return report;
    }

} // namespace SFT::Renderer::Graph
