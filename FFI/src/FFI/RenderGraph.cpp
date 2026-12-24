/// C ABI for the node render graph (plans/render-graph-v2.md): standalone graphs a foreign caller builds, runs and reads back, and the engine's own
/// frame graph (every frame feature as a node) that a caller can inspect and edit.
///
/// A standalone graph (`SturdyRenderGraph`) is bound to the engine's device and renderer. It knows the engine's built-in node types (`rt.blas_build`,
/// `rt.tlas_build`, `rt.ray_query`, `rt.trace_rays`); nodes are configured by typed properties and connected by pin names, and its buffers come from
/// `sturdy_render_graph_import_buffer`. Node types implemented in a foreign language are not part of this surface (a node's execute callback records
/// onto the C++ RenderGraph); the frame graph's `replace_feature` is likewise C++ only.

#include <Foundation/Foundation.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <Engine/Engine.hpp>
#include <Renderer/Graph/Definition.hpp>
#include <Renderer/Graph/EngineFeatures.hpp>
#include <Renderer/Graph/KernelPipelines.hpp>
#include <Renderer/Graph/Lowering.hpp>
#include <Renderer/Graph/RayTracingNodes.hpp>
#include <Renderer/Graph/Scheduler.hpp>
#include <Renderer/Graph/Serialize.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/RenderGraphNodes.hpp>

namespace {

    namespace G = SFT::Renderer::Graph;
    namespace E = SFT::Engine;

    using SFT::Ffi::HandleKind;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;
    using SFT::u64;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    [[nodiscard]] SturdyResult graph_failure(const G::GraphError &error) {
        using Code = G::GraphError::Code;
        switch (error.code) {
        case Code::UnknownNodeType:
        case Code::UnknownNode:
        case Code::UnknownPin:
        case Code::UnknownEdge:
        case Code::Stale: return set_error(STURDY_ERROR_NOT_AVAILABLE, error.message);
        default: return set_error(STURDY_ERROR_INVALID_ARGUMENT, error.message);
        }
    }

    // ---- JSON text (the output side only; the engine's own graph format comes from `Graph::to_json`) ----

    void json_string(std::string &out, std::string_view text) {
        out += '"';
        for (const char c : text) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char escape[8];
                    std::snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += escape;
                } else {
                    out += c;
                }
            }
        }
        out += '"';
    }

    void json_number(std::string &out, double value) {
        char text[40];
        std::snprintf(text, sizeof(text), "%.17g", std::isfinite(value) ? value : 0.0);
        out += text;
    }

    void json_property(std::string &out, const G::PropertyValue &value) {
        if (const auto *flag = std::get_if<bool>(&value)) {
            out += *flag ? "true" : "false";
        } else if (const auto *integer = std::get_if<SFT::i64>(&value)) {
            out += std::to_string(*integer);
        } else if (const auto *real = std::get_if<SFT::f64>(&value)) {
            json_number(out, *real);
        } else if (const auto *text = std::get_if<UString>(&value)) {
            json_string(out, text->cpp_string_view());
        } else if (const auto *numbers = std::get_if<std::vector<SFT::f64>>(&value)) {
            out += '[';
            for (std::size_t i = 0; i < numbers->size(); ++i) {
                if (i != 0) out += ',';
                json_number(out, (*numbers)[i]);
            }
            out += ']';
        }
    }

    void json_config(std::string &out, const G::PropertyBag &config) {
        out += '{';
        bool first = true;
        for (const auto &[key, value] : config.values()) {
            if (!first) out += ',';
            first = false;
            json_string(out, key);
            out += ':';
            json_property(out, value);
        }
        out += '}';
    }

    /// `{"revision":N,"nodes":[{name,type,root,one_shot,config}],"edges":[{from,from_pin,to,to_pin,temporal_frames}]}`, with `stage` on each node when given.
    void json_definition(std::string &out, const G::GraphDefinition &definition, const char *stage) {
        const G::GraphView view = definition.view();
        const auto name_of = [&](G::NodeId id) -> std::string {
            for (const G::NodeInfo &node : view.nodes) {
                if (node.id == id) return node.name.cpp_string();
            }
            return {};
        };
        out += "{\"revision\":" + std::to_string(view.revision) + ",";
        if (stage != nullptr) {
            out += "\"stage\":";
            json_string(out, stage);
            out += ',';
        }
        out += "\"nodes\":[";
        for (std::size_t i = 0; i < view.nodes.size(); ++i) {
            const G::NodeInfo &node = view.nodes[i];
            if (i != 0) out += ',';
            out += "{\"name\":";
            json_string(out, node.name);
            out += ",\"type\":";
            json_string(out, node.type);
            out += std::string(",\"root\":") + (node.root ? "true" : "false") + ",\"one_shot\":" + (node.one_shot ? "true" : "false") + ",\"config\":";
            json_config(out, node.config ? *node.config : G::PropertyBag{});
            out += '}';
        }
        out += "],\"edges\":[";
        for (std::size_t i = 0; i < view.edges.size(); ++i) {
            const G::EdgeInfo &edge = view.edges[i];
            if (i != 0) out += ',';
            out += "{\"from\":";
            json_string(out, name_of(edge.from));
            out += ",\"from_pin\":";
            json_string(out, edge.from_pin);
            out += ",\"to\":";
            json_string(out, name_of(edge.to));
            out += ",\"to_pin\":";
            json_string(out, edge.to_pin);
            out += ",\"temporal_frames\":" + std::to_string(edge.temporal_frames) + '}';
        }
        out += "]}";
    }

    // ---- standalone graphs ----

    struct GraphBox {
        E::Engine *engine = nullptr;
        std::shared_ptr<G::NodeRegistry> registry;
        std::shared_ptr<G::GraphDefinition> definition;
        std::shared_ptr<G::PipelineService> kernels;
        std::shared_ptr<G::RenderGraphBackend> backend;
        G::SchedulerConfig config;
        std::unique_ptr<G::GraphScheduler> scheduler;
        std::mutex mutex; // one execution at a time per graph; the C++ graph itself is thread safe, this protects the last-result fields
        G::ExecutionResult last;
        bool executed = false;
    };

    class Boxes {
      public:
        [[nodiscard]] u64 add(std::unique_ptr<GraphBox> box) {
            const std::lock_guard lock{mutex_};
            const u64 token = mint_handle(HandleKind::RenderGraph, box.get());
            items_.emplace(token, std::move(box));
            return token;
        }
        [[nodiscard]] SturdyResult get(u64 token, GraphBox **out) const noexcept {
            void *pointer = nullptr;
            const SturdyResult result = resolve_handle(token, HandleKind::RenderGraph, &pointer);
            if (result == STURDY_OK) *out = static_cast<GraphBox *>(pointer);
            return result;
        }
        [[nodiscard]] SturdyResult release(u64 token) {
            GraphBox *box = nullptr;
            if (const SturdyResult result = get(token, &box); result != STURDY_OK) return result;
            revoke_handle(token);
            std::unique_ptr<GraphBox> doomed;
            {
                const std::lock_guard lock{mutex_};
                if (const auto it = items_.find(token); it != items_.end()) {
                    doomed = std::move(it->second);
                    items_.erase(it);
                }
            }
            if (doomed && doomed->scheduler) doomed->scheduler->wait_idle(); // outside the lock: waits for the GPU
            return STURDY_OK;
        }

      private:
        mutable std::mutex mutex_;
        std::map<u64, std::unique_ptr<GraphBox>> items_;
    };

    Boxes g_graphs;

    [[nodiscard]] SturdyResult box_of(SturdyRenderGraph graph, GraphBox **out) noexcept { return g_graphs.get(graph.token, out); }

    [[nodiscard]] G::NodeId node_id(SturdyRenderGraphNode node) noexcept { return G::NodeId{node.index, node.generation}; }
    [[nodiscard]] SturdyRenderGraphNode node_out(G::NodeId id) noexcept { return SturdyRenderGraphNode{id.index, id.generation}; }

    [[nodiscard]] SturdyResult require_text(const char *text, const char *what) noexcept {
        return text == nullptr || text[0] == '\0' ? invalid(what) : STURDY_OK;
    }

    /// Null for a graph created without a device: it can be edited and saved, not run.
    [[nodiscard]] std::unique_ptr<G::GraphScheduler> make_scheduler(const GraphBox &box) {
        return box.backend ? std::make_unique<G::GraphScheduler>(box.definition, box.config) : nullptr;
    }

    [[nodiscard]] SturdyResult needs_device() noexcept {
        return set_error(STURDY_ERROR_NOT_AVAILABLE, "this graph has no device (the engine had none when it was created): it can be edited and saved, not executed");
    }

    template <class Body>
    [[nodiscard]] SturdyResult with_graph(SturdyRenderGraph graph, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            GraphBox *box = nullptr;
            if (const SturdyResult result = box_of(graph, &box); result != STURDY_OK) return result;
            return body(*box);
        });
    }

    template <class Body>
    [[nodiscard]] SturdyResult with_engine(SturdyEngine engine, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            E::Engine *resolved = nullptr;
            if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) return result;
            return body(*resolved);
        });
    }

    [[nodiscard]] SturdyResult set_property(GraphBox &box, SturdyRenderGraphNode node, const char *key, G::PropertyValue value) {
        if (const SturdyResult checked = require_text(key, "key must not be empty"); checked != STURDY_OK) return checked;
        auto changed = box.definition->set_property(node_id(node), key, std::move(value));
        return changed ? STURDY_OK : graph_failure(changed.error());
    }

    // ---- the engine's frame graph ----

    /// The node `name` in the frame graph: a feature name (`bloom` finds `engine.bloom`) or any node's name, in either stage.
    struct FrameNode {
        std::shared_ptr<G::GraphDefinition> definition;
        G::NodeId id{};
    };

    [[nodiscard]] std::optional<FrameNode> find_frame_node(G::EngineFrameGraph &graph, std::string_view name) {
        if (const auto feature = graph.node(name)) return FrameNode{graph.definition_of(name), *feature};
        for (const auto &definition : {graph.scene(), graph.post()}) {
            if (const auto found = definition->find_node(name)) return FrameNode{definition, *found};
        }
        return std::nullopt;
    }

    [[nodiscard]] SturdyResult check_node_type_desc(const SturdyNodeTypeDesc *desc, bool needs_name) noexcept {
        if (desc == nullptr) return invalid("desc must not be null");
        if (desc->struct_size < sizeof(SturdyNodeTypeDesc)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "desc->struct_size is too small");
        if (needs_name && (desc->name == nullptr || desc->name[0] == '\0')) return invalid("a node type needs a name");
        if (desc->describe == nullptr && desc->execute == nullptr) return invalid("a node type needs a describe or an execute callback");
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult set_frame_property(SturdyEngine engine, const char *node, const char *key, G::PropertyValue value) {
        if (const SturdyResult checked = require_text(node, "node must not be empty"); checked != STURDY_OK) return checked;
        if (const SturdyResult checked = require_text(key, "key must not be empty"); checked != STURDY_OK) return checked;
        return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
            G::EngineFrameGraph &graph = e.frame_graph();
            const auto found = find_frame_node(graph, node);
            if (!found) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no node with that name in the frame graph");
            auto changed = found->definition->set_property(found->id, key, std::move(value));
            return changed ? STURDY_OK : graph_failure(changed.error());
        });
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_render_graph_options_init(SturdyRenderGraphOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr) return invalid("options must not be null");
        *options = SturdyRenderGraphOptions{};
        options->struct_size = static_cast<uint32_t>(sizeof(SturdyRenderGraphOptions));
        options->max_in_flight = 2;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_create(SturdyEngine engine, const SturdyRenderGraphOptions *options, SturdyRenderGraph *out_graph) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_graph == nullptr) return invalid("out_graph must not be null");
        SturdyRenderGraphOptions chosen{};
        chosen.struct_size = static_cast<uint32_t>(sizeof(SturdyRenderGraphOptions));
        chosen.max_in_flight = 2;
        if (options != nullptr) {
            if (options->struct_size < sizeof(SturdyRenderGraphOptions)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "options->struct_size is too small");
            chosen = *options;
        }
        auto box = std::make_unique<GraphBox>();
        box->engine = &e;
        box->registry = std::make_shared<G::NodeRegistry>();
        G::register_ray_tracing_nodes(*box->registry);
        box->definition = std::make_shared<G::GraphDefinition>(box->registry);
        // With a device the graph can run; without one (a headless engine) it can still be built, inspected and saved.
        SFT::Renderer::Renderer *renderer = e.renderer();
        SFT::RHI::RhiDevice *device = e.rhi_device();
        if (renderer != nullptr && device != nullptr) {
            box->kernels = G::make_compute_kernel_service(*renderer);
            G::RenderGraphBackendConfig backend_config;
            backend_config.renderer = renderer;
            backend_config.placed_aliasing = chosen.placed_aliasing != STURDY_FALSE;
            backend_config.gpu_timestamps = chosen.gpu_timestamps != STURDY_FALSE;
            box->backend = std::make_shared<G::RenderGraphBackend>(*device, backend_config);
            box->config.backend = box->backend;
            box->config.pipelines = box->kernels;
            box->config.max_in_flight = chosen.max_in_flight == 0 ? 2u : chosen.max_in_flight;
            box->scheduler = make_scheduler(*box);
        }
        out_graph->token = g_graphs.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_release(SturdyRenderGraph graph) {
    return guarded([&]() -> SturdyResult { return g_graphs.release(graph.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_node_types_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        std::string text = "[";
        bool first = true;
        for (const UString &name : box.registry->names()) {
            if (!first) text += ',';
            first = false;
            json_string(text, name);
        }
        text += ']';
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_add_node(SturdyRenderGraph graph, const char *type, const char *name, SturdyRenderGraphNode *out_node) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(type, "type must not be empty"); checked != STURDY_OK) return checked;
        if (const SturdyResult checked = require_text(name, "name must not be empty"); checked != STURDY_OK) return checked;
        if (out_node == nullptr) return invalid("out_node must not be null");
        auto added = box.definition->add_node(type, name);
        if (!added) return graph_failure(added.error());
        *out_node = node_out(*added);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_remove_node(SturdyRenderGraph graph, SturdyRenderGraphNode node) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        auto removed = box.definition->remove_node(node_id(node));
        return removed ? STURDY_OK : graph_failure(removed.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_find_node(SturdyRenderGraph graph, const char *name, SturdyRenderGraphNode *out_node) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(name, "name must not be empty"); checked != STURDY_OK) return checked;
        if (out_node == nullptr) return invalid("out_node must not be null");
        const auto found = box.definition->find_node(name);
        if (!found) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no node with that name");
        *out_node = node_out(*found);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_connect(SturdyRenderGraph graph, SturdyRenderGraphNode from, const char *from_pin, SturdyRenderGraphNode to,
                                                         const char *to_pin, uint32_t temporal_frames, SturdyRenderGraphEdge *out_edge) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(from_pin, "from_pin must not be empty"); checked != STURDY_OK) return checked;
        if (const SturdyResult checked = require_text(to_pin, "to_pin must not be empty"); checked != STURDY_OK) return checked;
        auto connected = box.definition->connect(node_id(from), from_pin, node_id(to), to_pin, G::ConnectOptions{.temporal_frames = temporal_frames});
        if (!connected) return graph_failure(connected.error());
        if (out_edge != nullptr) *out_edge = SturdyRenderGraphEdge{connected->index, connected->generation};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_disconnect(SturdyRenderGraph graph, SturdyRenderGraphEdge edge) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        auto removed = box.definition->disconnect(G::EdgeId{edge.index, edge.generation});
        return removed ? STURDY_OK : graph_failure(removed.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_bool(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, SturdyBool value) {
    return with_graph(graph, [&](GraphBox &box) { return set_property(box, node, key, value != STURDY_FALSE); });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_int(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, int64_t value) {
    return with_graph(graph, [&](GraphBox &box) { return set_property(box, node, key, static_cast<SFT::i64>(value)); });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_double(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, double value) {
    return with_graph(graph, [&](GraphBox &box) { return set_property(box, node, key, static_cast<SFT::f64>(value)); });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_string(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, const char *value) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (value == nullptr) return invalid("value must not be null");
        return set_property(box, node, key, std::string(value));
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_doubles(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, const double *values,
                                                                      size_t count) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (values == nullptr && count != 0) return invalid("values must not be null when count is nonzero");
        return set_property(box, node, key, std::vector<SFT::f64>(values, values + count));
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_root(SturdyRenderGraph graph, SturdyRenderGraphNode node, SturdyBool root) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (!box.definition->node(node_id(node))) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no such node");
        box.definition->set_root(node_id(node), root != STURDY_FALSE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_one_shot(SturdyRenderGraph graph, SturdyRenderGraphNode node, SturdyBool one_shot) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (!box.definition->node(node_id(node))) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no such node");
        box.definition->set_one_shot(node_id(node), one_shot != STURDY_FALSE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_import_buffer(SturdyRenderGraph graph, const char *name, SturdyBuffer buffer, uint64_t size) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(name, "name must not be empty"); checked != STURDY_OK) return checked;
        if (buffer.id == 0) return invalid("buffer must be a valid buffer handle");
        if (!box.backend) return needs_device();
        box.backend->import_buffer(name, SFT::RHI::BufferHandle{buffer.id}, size);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_execute(SturdyRenderGraph graph, uint32_t timeout_ms, SturdyRenderGraphResult *out_result) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (!box.scheduler) return needs_device();
        const std::lock_guard lock{box.mutex};
        G::ExecutionHandle handle = box.scheduler->flush();
        const bool finished = handle.wait(G::ExecutionStage::GpuComplete, std::chrono::milliseconds(timeout_ms == 0 ? 10000u : timeout_ms));
        box.last = handle.result();
        box.executed = true;
        if (out_result != nullptr) {
            SturdyRenderGraphResult result{};
            result.struct_size = static_cast<uint32_t>(sizeof(SturdyRenderGraphResult));
            if (!finished) {
                result.outcome = STURDY_RENDER_GRAPH_OUTCOME_TIMED_OUT;
            } else {
                switch (box.last.outcome) {
                case G::ExecutionOutcome::Complete: result.outcome = STURDY_RENDER_GRAPH_OUTCOME_COMPLETE; break;
                case G::ExecutionOutcome::Cancelled: result.outcome = STURDY_RENDER_GRAPH_OUTCOME_CANCELLED; break;
                case G::ExecutionOutcome::Running: result.outcome = STURDY_RENDER_GRAPH_OUTCOME_TIMED_OUT; break;
                default: result.outcome = STURDY_RENDER_GRAPH_OUTCOME_FAILED; break;
                }
            }
            for (const G::Diagnostic &d : box.last.diagnostics) {
                if (d.severity == G::Severity::Error) ++result.error_count;
                if (d.severity == G::Severity::Warning) ++result.warning_count;
            }
            if (const auto snapshot = handle.snapshot()) result.scheduled_nodes = snapshot->stats().scheduled;
            result.queue_segments = box.backend->last_segment_count();
            result.placed_heaps = box.backend->last_placed_heap_count();
            result.placed_textures = box.backend->last_placed_texture_count();
            *out_result = result;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_last_message(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        const std::lock_guard lock{box.mutex};
        return copy_string_out(box.last.message, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_diagnostics_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        const std::lock_guard lock{box.mutex};
        std::string text = "[";
        for (std::size_t i = 0; i < box.last.diagnostics.size(); ++i) {
            const G::Diagnostic &d = box.last.diagnostics[i];
            if (i != 0) text += ',';
            text += "{\"severity\":";
            json_string(text, d.severity == G::Severity::Error ? "error" : d.severity == G::Severity::Warning ? "warning" : "info");
            text += ",\"code\":";
            json_string(text, d.code);
            text += ",\"node\":";
            json_string(text, d.node);
            text += ",\"pin\":";
            json_string(text, d.pin);
            text += ",\"message\":";
            json_string(text, d.message);
            text += '}';
        }
        text += ']';
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_wait_pipelines(SturdyRenderGraph graph, uint32_t timeout_ms, SturdyBool *out_ready) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (!box.kernels) return needs_device();
        // Idle means nothing queued and nothing running; bound the wait so a stuck compile cannot hang the caller.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms == 0 ? 10000u : timeout_ms);
        const auto idle = [&] {
            const G::PipelineServiceStats stats = box.kernels->stats();
            return stats.running == 0 && stats.queued == 0;
        };
        while (!idle() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (out_ready != nullptr) *out_ready = idle() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_exported_texture(SturdyRenderGraph graph, const char *name, SturdyTexture *out_texture, uint32_t *out_width,
                                                                  uint32_t *out_height) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(name, "name must not be empty"); checked != STURDY_OK) return checked;
        if (out_texture == nullptr) return invalid("out_texture must not be null");
        if (!box.backend) return needs_device();
        const auto exported = box.backend->exported_texture(name);
        if (!exported) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no exported texture with that name (a node's pin is named \"<node>.<pin>\"; was the graph executed?)");
        out_texture->id = exported->texture.value;
        if (out_width != nullptr) *out_width = exported->extent.width;
        if (out_height != nullptr) *out_height = exported->extent.height;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_release_export(SturdyRenderGraph graph, const char *name) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(name, "name must not be empty"); checked != STURDY_OK) return checked;
        if (!box.backend) return needs_device();
        box.backend->release_export(name);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_describe_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        std::string text;
        json_definition(text, *box.definition, nullptr);
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_save_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult { return copy_string_out(G::to_json(*box.definition, true), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_load_json(SturdyRenderGraph graph, const char *json) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = require_text(json, "json must not be empty"); checked != STURDY_OK) return checked;
        auto loaded = G::from_json(json, box.registry);
        if (!loaded) return graph_failure(loaded.error());
        const std::lock_guard lock{box.mutex};
        if (box.scheduler) box.scheduler->wait_idle(); // nothing may still be running against the definition being replaced
        box.definition = std::move(*loaded);
        box.scheduler = make_scheduler(box);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_render_graph_register_node_type(SturdyRenderGraph graph, const SturdyNodeTypeDesc *desc) {
    return with_graph(graph, [&](GraphBox &box) -> SturdyResult {
        if (const SturdyResult checked = check_node_type_desc(desc, true); checked != STURDY_OK) return checked;
        box.registry->register_type(SFT::Ffi::make_foreign_node_type(desc->name, *desc));
        (void)box.definition->refresh_node_types(); // nodes already of this type pick the new implementation up
        return STURDY_OK;
    });
}

// ---- the engine's frame graph ----

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_installed(SturdyEngine engine, SturdyBool *out_installed) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (out_installed == nullptr) return invalid("out_installed must not be null");
        *out_installed = e.frame_graph().installed() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_install(SturdyEngine engine) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.frame_graph().install();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_uninstall(SturdyEngine engine) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.frame_graph().uninstall();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_rebuild(SturdyEngine engine) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.frame_graph().rebuild();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_sync_features(SturdyEngine engine) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        e.frame_graph().sync_features();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_describe_json(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        G::EngineFrameGraph &graph = e.frame_graph();
        std::string text = std::string("{\"installed\":") + (graph.installed() ? "true" : "false") + ",\"scene\":";
        json_definition(text, *graph.scene(), "scene");
        text += ",\"post\":";
        json_definition(text, *graph.post(), "post");
        text += '}';
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_remove_feature(SturdyEngine engine, const char *feature) {
    if (const SturdyResult checked = require_text(feature, "feature must not be empty"); checked != STURDY_OK) return checked;
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        return e.frame_graph().remove_feature(feature) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the frame graph has no node for that feature");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_node_types_json(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        std::string text = "[";
        bool first = true;
        for (const UString &name : e.frame_graph().registry()->names()) {
            if (!first) text += ',';
            first = false;
            json_string(text, name);
        }
        text += ']';
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_register_node_type(SturdyEngine engine, const SturdyNodeTypeDesc *desc) {
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult checked = check_node_type_desc(desc, true); checked != STURDY_OK) return checked;
        G::EngineFrameGraph &graph = e.frame_graph();
        graph.registry()->register_type(SFT::Ffi::make_foreign_node_type(desc->name, *desc, true));
        (void)graph.scene()->refresh_node_types();
        (void)graph.post()->refresh_node_types();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_replace_feature(SturdyEngine engine, const char *feature, const SturdyNodeTypeDesc *desc) {
    if (const SturdyResult checked = require_text(feature, "feature must not be empty"); checked != STURDY_OK) return checked;
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (const SturdyResult checked = check_node_type_desc(desc, false); checked != STURDY_OK) return checked;
        const bool replaced = e.frame_graph().replace_feature(feature, SFT::Ffi::make_foreign_node_type(std::string("engine.") + feature, *desc, true));
        return replaced ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the frame graph has no node for that feature (install it first, and use the pipeline's feature name)");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_insert_after(SturdyEngine engine, const char *anchor, SturdyFrameGraphStage stage, const char *type, const char *name) {
    if (const SturdyResult checked = require_text(anchor, "anchor must not be empty"); checked != STURDY_OK) return checked;
    if (const SturdyResult checked = require_text(type, "type must not be empty"); checked != STURDY_OK) return checked;
    if (const SturdyResult checked = require_text(name, "name must not be empty"); checked != STURDY_OK) return checked;
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        if (stage != STURDY_FRAME_GRAPH_STAGE_SCENE && stage != STURDY_FRAME_GRAPH_STAGE_POST) return invalid("unknown stage");
        G::EngineFrameGraph &graph = e.frame_graph();
        const auto found = find_frame_node(graph, anchor);
        if (!found) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no node with that name in the frame graph");
        auto added = graph.insert_after(found->id, stage == STURDY_FRAME_GRAPH_STAGE_SCENE ? SFT::Renderer::FrameStage::Scene : SFT::Renderer::FrameStage::Post, type, name);
        return added ? STURDY_OK : graph_failure(added.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_remove_node(SturdyEngine engine, const char *node) {
    if (const SturdyResult checked = require_text(node, "node must not be empty"); checked != STURDY_OK) return checked;
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        G::EngineFrameGraph &graph = e.frame_graph();
        const auto found = find_frame_node(graph, node);
        if (!found) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no node with that name in the frame graph");
        const SFT::Renderer::FrameStage stage = found->definition == graph.scene() ? SFT::Renderer::FrameStage::Scene : SFT::Renderer::FrameStage::Post;
        return graph.remove(found->id, stage) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the node could not be removed");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_connect(SturdyEngine engine, const char *from_node, const char *from_pin, const char *to_node, const char *to_pin) {
    for (const auto &[text, what] : {std::pair{from_node, "from_node must not be empty"}, std::pair{from_pin, "from_pin must not be empty"}, std::pair{to_node, "to_node must not be empty"},
                                     std::pair{to_pin, "to_pin must not be empty"}}) {
        if (const SturdyResult checked = require_text(text, what); checked != STURDY_OK) return checked;
    }
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        G::EngineFrameGraph &graph = e.frame_graph();
        const auto from = find_frame_node(graph, from_node);
        const auto to = find_frame_node(graph, to_node);
        if (!from || !to) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no node with that name in the frame graph");
        if (from->definition != to->definition) return invalid("the two nodes are in different stages; a connection stays inside one stage");
        auto connected = from->definition->connect(from->id, from_pin, to->id, to_pin);
        return connected ? STURDY_OK : graph_failure(connected.error());
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_disconnect_input(SturdyEngine engine, const char *node, const char *pin) {
    if (const SturdyResult checked = require_text(node, "node must not be empty"); checked != STURDY_OK) return checked;
    if (const SturdyResult checked = require_text(pin, "pin must not be empty"); checked != STURDY_OK) return checked;
    return with_engine(engine, [&](E::Engine &e) -> SturdyResult {
        G::EngineFrameGraph &graph = e.frame_graph();
        const auto found = find_frame_node(graph, node);
        if (!found) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no node with that name in the frame graph");
        bool cut = false;
        for (const G::EdgeInfo &edge : found->definition->edges_of(found->id)) {
            if (edge.to == found->id && edge.to_pin == pin) {
                if (auto removed = found->definition->disconnect(edge.id); !removed) return graph_failure(removed.error());
                cut = true;
            }
        }
        return cut ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "nothing is connected to that input");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_bool(SturdyEngine engine, const char *node, const char *key, SturdyBool value) {
    return guarded([&]() -> SturdyResult { return set_frame_property(engine, node, key, value != STURDY_FALSE); });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_int(SturdyEngine engine, const char *node, const char *key, int64_t value) {
    return guarded([&]() -> SturdyResult { return set_frame_property(engine, node, key, static_cast<SFT::i64>(value)); });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_double(SturdyEngine engine, const char *node, const char *key, double value) {
    return guarded([&]() -> SturdyResult { return set_frame_property(engine, node, key, static_cast<SFT::f64>(value)); });
}

SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_string(SturdyEngine engine, const char *node, const char *key, const char *value) {
    return guarded([&]() -> SturdyResult {
        if (value == nullptr) return invalid("value must not be null");
        return set_frame_property(engine, node, key, std::string(value));
    });
}

} // extern "C"
