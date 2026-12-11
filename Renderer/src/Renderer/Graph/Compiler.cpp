#include <Renderer/Graph/Compiler.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace SFT::Renderer::Graph {

    namespace {

        [[nodiscard]] Diagnostic diag(Severity severity, std::string code, std::string node, std::string pin, std::string message) {
            return Diagnostic{severity, std::move(code), std::move(node), std::move(pin), std::move(message)};
        }

        // ---- flattening --------------------------------------------------------------------------------------------------------------

        struct FlatNode {
            NodeInfo info;
            std::string path;
            NodeId source{};
        };

        struct FlatEdge {
            u32 from = 0;
            std::string from_pin;
            u32 to = 0;
            std::string to_pin;
            u32 temporal = 0;
        };

        struct Endpoint {
            u32 flat = ~0u;
            std::string pin;
        };

        struct Flat {
            std::vector<FlatNode> nodes;
            std::vector<FlatEdge> edges;
            std::vector<Diagnostic> diagnostics;
        };

        struct NodeMap {
            std::unordered_map<u32, u32> flat_of;
            std::unordered_map<u32, std::unordered_map<std::string, Endpoint>> exposure_in;
            std::unordered_map<u32, std::unordered_map<std::string, Endpoint>> exposure_out;
        };

        [[nodiscard]] std::optional<Endpoint> resolve_endpoint(const NodeMap &map, u32 node_index, const std::string &pin, PinDirection direction) {
            if (const auto it = map.flat_of.find(node_index); it != map.flat_of.end()) return Endpoint{it->second, pin};
            const auto &exposures = direction == PinDirection::Input ? map.exposure_in : map.exposure_out;
            const auto outer = exposures.find(node_index);
            if (outer == exposures.end()) return std::nullopt;
            const auto it = outer->second.find(pin);
            if (it == outer->second.end()) return std::nullopt;
            return it->second;
        }

        NodeMap flatten(const GraphView &view, const std::string &prefix, bool top, int depth, Flat &out) {
            NodeMap map;
            if (depth > 16) {
                out.diagnostics.push_back(diag(Severity::Error, "subgraph-depth", prefix, {}, "subgraphs are nested more than 16 levels deep"));
                return map;
            }
            for (const NodeInfo &info : view.nodes) {
                if (info.subgraph) continue;
                map.flat_of[info.id.index] = static_cast<u32>(out.nodes.size());
                out.nodes.push_back(FlatNode{info, prefix + info.name, top ? info.id : NodeId{}});
            }
            for (const NodeInfo &info : view.nodes) {
                if (!info.subgraph) continue;
                const GraphView inner_view = info.subgraph->view();
                const NodeMap inner = flatten(inner_view, prefix + info.name + "/", false, depth + 1, out);
                for (const SubgraphExposure &exposure : info.exposures) {
                    const NodeInfo *inner_node = nullptr;
                    for (const NodeInfo &candidate : inner_view.nodes) {
                        if (candidate.name == exposure.inner_node) inner_node = &candidate;
                    }
                    std::optional<Endpoint> resolved;
                    if (inner_node != nullptr) resolved = resolve_endpoint(inner, inner_node->id.index, exposure.inner_pin, exposure.direction);
                    if (!resolved) {
                        out.diagnostics.push_back(diag(Severity::Error, "bad-subgraph-pin", prefix + info.name, exposure.outer_pin,
                                                       "the exposed pin '" + exposure.inner_node + "." + exposure.inner_pin + "' no longer exists"));
                        continue;
                    }
                    auto &target = exposure.direction == PinDirection::Input ? map.exposure_in : map.exposure_out;
                    target[info.id.index][exposure.outer_pin] = std::move(*resolved);
                }
            }
            for (const EdgeInfo &edge : view.edges) {
                const auto from = resolve_endpoint(map, edge.from.index, edge.from_pin, PinDirection::Output);
                const auto to = resolve_endpoint(map, edge.to.index, edge.to_pin, PinDirection::Input);
                if (!from || !to) {
                    out.diagnostics.push_back(diag(Severity::Error, "unresolved-edge", prefix, edge.to_pin, "a connection ends on a subgraph pin that no longer resolves"));
                    continue;
                }
                out.edges.push_back(FlatEdge{from->flat, from->pin, to->flat, to->pin, edge.temporal_frames});
            }
            return map;
        }

        // ---- small helpers -----------------------------------------------------------------------------------------------------------

        struct Bits {
            std::vector<u64> words;
            explicit Bits(usize n = 0) : words((n + 63) / 64, 0) {}
            void set(usize i) { words[i >> 6] |= 1ull << (i & 63); }
            [[nodiscard]] bool test(usize i) const { return (words[i >> 6] >> (i & 63)) & 1ull; }
            void merge(const Bits &o) {
                for (usize i = 0; i < words.size(); ++i) words[i] |= o.words[i];
            }
        };

        [[nodiscard]] bool is_gpu_graphics_kind(NodeKind kind) noexcept { return kind == NodeKind::Graphics || kind == NodeKind::RayTracing; }

        [[nodiscard]] const char *queue_name(RHI::QueueClass queue) noexcept {
            switch (queue) {
                case RHI::QueueClass::Graphics: return "graphics";
                case RHI::QueueClass::Compute: return "compute";
                case RHI::QueueClass::Transfer: return "transfer";
                default: return "other";
            }
        }

        [[nodiscard]] const char *access_name(AccessKind a) noexcept {
            switch (a) {
                case AccessKind::SampledRead: return "sampled";
                case AccessKind::StorageRead: return "storage-read";
                case AccessKind::StorageWrite: return "storage-write";
                case AccessKind::StorageReadWrite: return "storage-rw";
                case AccessKind::ColorAttachmentWrite: return "color";
                case AccessKind::DepthAttachmentWrite: return "depth-write";
                case AccessKind::DepthAttachmentRead: return "depth-read";
                case AccessKind::TransferRead: return "copy-src";
                case AccessKind::TransferWrite: return "copy-dst";
                case AccessKind::IndirectRead: return "indirect";
                case AccessKind::VertexIndexRead: return "vertex-index";
                case AccessKind::UniformRead: return "uniform";
                case AccessKind::AccelerationStructureRead: return "as-read";
                case AccessKind::AccelerationStructureBuild: return "as-build";
                case AccessKind::Present: return "present";
                case AccessKind::HostRead: return "host-read";
                case AccessKind::Token: return "token";
            }
            return "?";
        }

    } // namespace

    // ---- snapshot accessors ----------------------------------------------------------------------------------------------------------

    bool GraphSnapshot::has_errors() const noexcept {
        return std::ranges::any_of(diagnostics_, [](const Diagnostic &d) { return d.severity == Severity::Error; });
    }

    const PlannedNode *GraphSnapshot::find(std::string_view path) const noexcept {
        for (const PlannedNode &n : nodes_) {
            if (n.path == path) return &n;
        }
        return nullptr;
    }

    std::vector<NodeId> GraphSnapshot::one_shot_sources() const {
        std::vector<NodeId> out;
        for (const PlannedNode &n : nodes_) {
            if (n.one_shot && n.source && n.state == NodeState::Planned) out.push_back(n.source);
        }
        return out;
    }

    std::vector<std::pair<u32, u32>> GraphSnapshot::dependency_edges() const {
        std::vector<std::pair<u32, u32>> out;
        for (const u32 index : order_) {
            for (const u32 dep : nodes_[index].dependencies) out.emplace_back(dep, index);
        }
        return out;
    }

    std::string GraphSnapshot::describe() const {
        std::ostringstream s;
        s << "graph revision " << definition_revision_ << ", plan " << std::hex << plan_hash_ << std::dec << ": " << stats_.scheduled << " scheduled, " << stats_.culled
          << " culled, " << stats_.invalid << " invalid, " << stats_.levels << " levels, " << stats_.reused_nodes << " reused / " << stats_.recompiled_nodes << " recompiled\n";
        for (usize level = 0; level < levels_.size(); ++level) {
            s << "level " << level << ":";
            for (const u32 n : levels_[level]) {
                s << ' ' << nodes_[n].path << '@' << (nodes_[n].uses_queue ? queue_name(nodes_[n].queue) : "cpu");
            }
            s << '\n';
        }
        for (const PlannedResource &r : resources_) {
            s << "resource " << r.index << ' ' << r.name << " [" << r.first_use << ',' << r.last_use << "] " << r.desc.estimated_bytes() << "B";
            if (r.alias_group != ~0u) s << " alias-group " << r.alias_group;
            if (r.history_slots > 1) s << " history " << r.history_slots;
            if (r.exported) s << " exported";
            s << '\n';
        }
        for (const QueueSync &q : syncs_) {
            s << "sync " << nodes_[q.signal_node].path << '(' << queue_name(q.signal_queue) << ") -> " << nodes_[q.wait_node].path << '(' << queue_name(q.wait_queue) << ") value " << q.value << '\n';
        }
        for (const PlannedBarrier &b : barriers_) {
            s << "barrier res " << b.resource << ' ' << (b.src_node == ~0u ? "<none>" : nodes_[b.src_node].path) << '(' << access_name(b.src_access) << ") -> " << nodes_[b.dst_node].path << '('
              << access_name(b.dst_access) << ')' << (b.cross_queue ? " cross-queue" : "") << '\n';
        }
        for (const Diagnostic &d : diagnostics_) {
            s << (d.severity == Severity::Error ? "error " : d.severity == Severity::Warning ? "warning " : "info ") << d.code << ' ' << d.node << ' ' << d.message << '\n';
        }
        return s.str();
    }

    std::string GraphSnapshot::to_dot() const {
        std::ostringstream s;
        s << "digraph render_graph {\n  rankdir=LR;\n";
        for (const PlannedNode &n : nodes_) {
            const char *color = n.state == NodeState::Invalid ? "red" : n.state == NodeState::Culled ? "gray" : (n.queue == RHI::QueueClass::Compute && n.uses_queue ? "orange" : "black");
            s << "  \"" << n.path << "\" [color=" << color << ", label=\"" << n.path << "\\n" << n.type << "\"];\n";
        }
        for (const auto &[from, to] : dependency_edges()) s << "  \"" << nodes_[from].path << "\" -> \"" << nodes_[to].path << "\";\n";
        s << "}\n";
        return s.str();
    }

    // ---- compile ---------------------------------------------------------------------------------------------------------------------

    std::shared_ptr<const GraphSnapshot> GraphCompiler::compile(const GraphDefinition &definition, const CompileOptions &options, const std::shared_ptr<const GraphSnapshot> &previous) {
        const GraphView view = definition.view();
        Flat flat;
        (void)flatten(view, {}, true, 0, flat);
        const u32 N = static_cast<u32>(flat.nodes.size());
        const u64 caps_hash = options.capabilities.hash();

        // Adjacency (same-execution edges order things; temporal edges only carry data across executions).
        std::vector<std::vector<u32>> incoming(N), outgoing(N);
        for (u32 e = 0; e < flat.edges.size(); ++e) {
            incoming[flat.edges[e].to].push_back(e);
            outgoing[flat.edges[e].from].push_back(e);
        }

        // Topological order of the whole graph (cycle detection and key computation).
        std::vector<u32> indegree(N, 0);
        for (const FlatEdge &e : flat.edges) {
            if (e.temporal == 0) ++indegree[e.to];
        }
        std::vector<u32> topo;
        {
            std::priority_queue<u32, std::vector<u32>, std::greater<>> ready;
            for (u32 n = 0; n < N; ++n) {
                if (indegree[n] == 0) ready.push(n);
            }
            while (!ready.empty()) {
                const u32 n = ready.top();
                ready.pop();
                topo.push_back(n);
                for (const u32 e : outgoing[n]) {
                    if (flat.edges[e].temporal == 0 && --indegree[flat.edges[e].to] == 0) ready.push(flat.edges[e].to);
                }
            }
        }
        std::vector<bool> in_topo(N, false);
        for (const u32 n : topo) in_topo[n] = true;

        // Structural keys: the node's own declaration + everything upstream of it.
        std::vector<u64> key(N, 0);
        const auto compute_key = [&](u32 n) {
            const FlatNode &fn = flat.nodes[n];
            u64 h = hash_combine(hash_string(fn.info.type), fn.info.config ? fn.info.config->hash() : 0);
            h = hash_combine(h, fn.info.decl.signature_hash());
            h = hash_combine(h, fn.info.revision);
            h = hash_combine(h, fn.info.root ? 1u : 0u);
            h = hash_combine(h, caps_hash);
            std::vector<u64> ups;
            for (const u32 e : incoming[n]) {
                const FlatEdge &edge = flat.edges[e];
                u64 u = hash_combine(hash_string(edge.to_pin), hash_string(edge.from_pin));
                u = hash_combine(u, key[edge.from]);
                u = hash_combine(u, edge.temporal);
                ups.push_back(u);
            }
            std::ranges::sort(ups);
            for (const u64 u : ups) h = hash_combine(h, u);
            key[n] = h;
        };
        for (const u32 n : topo) compute_key(n);
        for (u32 n = 0; n < N; ++n) {
            if (!in_topo[n]) compute_key(n);
        }

        // Whole-input fingerprint: identical input returns the previous snapshot.
        u64 input_hash = hash_combine(caps_hash, options.alias_resources ? 1u : 0u);
        input_hash = hash_combine(input_hash, options.auto_async_compute ? 1u : 0u);
        for (const auto &[name, extent] : options.sizes) {
            input_hash = hash_combine(input_hash, hash_string(name));
            input_hash = hash_combine(input_hash, hash_combine(extent.width, hash_combine(extent.height, extent.depth_or_layers)));
        }
        for (const NodeId id : options.only_roots) input_hash = hash_combine(input_hash, hash_combine(id.index, id.generation));
        for (u32 n = 0; n < N; ++n) input_hash = hash_combine(input_hash, hash_combine(hash_string(flat.nodes[n].path), key[n]));
        input_hash = hash_combine(input_hash, flat.nodes.size());
        input_hash = hash_combine(input_hash, flat.edges.size());
        if (previous && previous->input_hash_ == input_hash) {
            auto same = std::make_shared<GraphSnapshot>(*previous);
            same->stats_.unchanged = true;
            same->stats_.reused_nodes = same->stats_.nodes;
            same->stats_.recompiled_nodes = 0;
            same->definition_revision_ = view.revision;
            return same;
        }

        auto snapshot = std::make_shared<GraphSnapshot>();
        GraphSnapshot &snap = *snapshot;
        snap.definition_revision_ = view.revision;
        snap.input_hash_ = input_hash;
        snap.diagnostics_ = std::move(flat.diagnostics);
        snap.nodes_.resize(N);
        std::vector<std::vector<Diagnostic>> node_diags(N);

        // ---- per-node analysis (cached by structural key) ----
        const auto analyze = [&](u32 n) {
            std::vector<Diagnostic> out;
            const FlatNode &fn = flat.nodes[n];
            const NodeDecl &decl = fn.info.decl;
            const std::string &path = fn.path;
            std::unordered_set<std::string> seen;
            for (const PinDecl &pin : decl.pins) {
                if (!seen.insert((pin.direction == PinDirection::Input ? "i:" : "o:") + pin.name).second) {
                    out.push_back(diag(Severity::Error, "duplicate-pin", path, pin.name, "the node declares pin '" + pin.name + "' twice"));
                }
                if (pin.direction == PinDirection::Output && !pin.in_place_of.empty()) {
                    const PinDecl *src = decl.find_pin(pin.in_place_of, PinDirection::Input);
                    if (src == nullptr || src->type != pin.type) {
                        out.push_back(diag(Severity::Error, "bad-in-place", path, pin.name, "'" + pin.name + "' updates input '" + pin.in_place_of + "' in place, which is missing or of another type"));
                    }
                }
            }
            for (const std::string &feature : decl.required_features) {
                if (!options.capabilities.supports(feature)) {
                    out.push_back(diag(Severity::Error, "unsupported-feature", path, {}, "the backend does not support '" + feature + "'"));
                }
            }
            if (decl.queue_required) {
                if (decl.queue == QueueHint::AsyncCompute && !options.capabilities.async_compute) {
                    out.push_back(diag(Severity::Error, "queue-unavailable", path, {}, "the node requires the async compute queue, which this backend does not have"));
                } else if (decl.queue == QueueHint::Transfer && !options.capabilities.transfer_queue) {
                    out.push_back(diag(Severity::Error, "queue-unavailable", path, {}, "the node requires a transfer queue, which this backend does not have"));
                }
            }
            for (const PinDecl &pin : decl.pins) {
                if (pin.direction != PinDirection::Input) continue;
                u32 drivers = 0;
                for (const u32 e : incoming[n]) {
                    const FlatEdge &edge = flat.edges[e];
                    if (edge.to_pin != pin.name) continue;
                    ++drivers;
                    const PinDecl *prod = flat.nodes[edge.from].info.decl.find_pin(edge.from_pin, PinDirection::Output);
                    if (prod == nullptr) {
                        out.push_back(diag(Severity::Error, "unknown-pin", path, pin.name, "connected to '" + edge.from_pin + "' on '" + flat.nodes[edge.from].path + "', which has no such output"));
                        continue;
                    }
                    if (prod->type != pin.type && std::ranges::find(pin.accepts, prod->type) == pin.accepts.end()) {
                        out.push_back(diag(Severity::Error, "type-mismatch", path, pin.name, "'" + pin.name + "' takes " + pin.type + " but is fed " + prod->type + " from '" + flat.nodes[edge.from].path + "'"));
                    }
                    if (prod->resource.kind == ResourceKind::Texture && pin.required_texture_usage != RHI::TextureUsage::None &&
                        (static_cast<u32>(prod->resource.texture.usage) & static_cast<u32>(pin.required_texture_usage)) != static_cast<u32>(pin.required_texture_usage)) {
                        out.push_back(diag(Severity::Error, "usage-mismatch", path, pin.name, "the producer '" + flat.nodes[edge.from].path + "' does not declare the texture usage this input needs"));
                    }
                    if (prod->resource.kind == ResourceKind::Buffer && pin.required_buffer_usage != RHI::BufferUsage::None &&
                        (static_cast<u32>(prod->resource.buffer.usage) & static_cast<u32>(pin.required_buffer_usage)) != static_cast<u32>(pin.required_buffer_usage)) {
                        out.push_back(diag(Severity::Error, "usage-mismatch", path, pin.name, "the producer '" + flat.nodes[edge.from].path + "' does not declare the buffer usage this input needs"));
                    }
                }
                if (drivers == 0 && !pin.optional) out.push_back(diag(Severity::Error, "missing-input", path, pin.name, "required input '" + pin.name + "' is not connected"));
                if (drivers > 1 && !pin.multi) out.push_back(diag(Severity::Error, "multiple-drivers", path, pin.name, "input '" + pin.name + "' has more than one connection"));
            }
            return out;
        };

        std::unordered_map<std::string, GraphSnapshot::CachedAnalysis> new_cache;
        for (u32 n = 0; n < N; ++n) {
            const std::string &path = flat.nodes[n].path;
            const auto cached = previous ? previous->cache_.find(path) : std::unordered_map<std::string, GraphSnapshot::CachedAnalysis>::const_iterator{};
            if (previous && cached != previous->cache_.end() && cached->second.key == key[n]) {
                node_diags[n] = cached->second.diagnostics;
                ++snap.stats_.reused_nodes;
            } else {
                node_diags[n] = analyze(n);
                ++snap.stats_.recompiled_nodes;
            }
            new_cache[path] = GraphSnapshot::CachedAnalysis{key[n], node_diags[n]};
        }
        snap.cache_ = std::move(new_cache);

        // ---- planned node table ----
        for (u32 n = 0; n < N; ++n) {
            PlannedNode &p = snap.nodes_[n];
            const FlatNode &fn = flat.nodes[n];
            p.index = n;
            p.source = fn.source;
            p.path = fn.path;
            p.type = fn.info.type;
            p.node_type = fn.info.node_type;
            p.config = fn.info.config;
            p.decl = fn.info.decl;
            p.one_shot = fn.info.one_shot;
            p.key = key[n];
            const bool has_error = std::ranges::any_of(node_diags[n], [](const Diagnostic &d) { return d.severity == Severity::Error; });
            p.state = has_error ? NodeState::Invalid : NodeState::Planned;
        }

        // Edges that still carry data (producer valid); `edge_active` shrinks as nodes turn invalid.
        std::vector<bool> edge_active(flat.edges.size(), true);
        std::vector<Diagnostic> propagation;
        const auto drop_invalid_inputs = [&](u32 n) {
            PlannedNode &p = snap.nodes_[n];
            for (const PinDecl &pin : p.decl.pins) {
                if (pin.direction != PinDirection::Input) continue;
                u32 live_edges = 0, total = 0;
                for (const u32 e : incoming[n]) {
                    if (flat.edges[e].to_pin != pin.name || !edge_active[e]) continue;
                    ++total;
                    if (snap.nodes_[flat.edges[e].from].state == NodeState::Invalid) edge_active[e] = false;
                    else ++live_edges;
                }
                if (live_edges == 0 && total > 0 && !pin.optional && p.state != NodeState::Invalid) {
                    p.state = NodeState::Invalid;
                    propagation.push_back(diag(Severity::Warning, "dependency-invalid", p.path, pin.name, "not scheduled: the node feeding '" + pin.name + "' is invalid"));
                }
            }
        };
        for (const u32 n : topo) drop_invalid_inputs(n);

        // Cycles: whatever Kahn could not order is in or downstream of a cycle.
        if (topo.size() != N) {
            std::vector<u32> rest;
            for (u32 n = 0; n < N; ++n) {
                if (!in_topo[n]) rest.push_back(n);
            }
            // Strip nodes that only sit downstream of a cycle (no outgoing edge inside the remainder) to name just the cycle members.
            std::unordered_set<u32> remain(rest.begin(), rest.end());
            for (bool changed = true; changed;) {
                changed = false;
                for (auto it = remain.begin(); it != remain.end();) {
                    bool has_out = false;
                    for (const u32 e : outgoing[*it]) {
                        if (flat.edges[e].temporal == 0 && remain.contains(flat.edges[e].to)) has_out = true;
                    }
                    if (!has_out) { it = remain.erase(it); changed = true; } else ++it;
                }
            }
            std::vector<std::string> names;
            for (const u32 n : remain) names.push_back(flat.nodes[n].path);
            std::ranges::sort(names);
            std::string list;
            for (usize i = 0; i < names.size() && i < 8; ++i) list += (i ? ", " : "") + names[i];
            if (names.size() > 8) list += ", ...";
            snap.diagnostics_.push_back(diag(Severity::Error, "cycle", names.empty() ? std::string{} : names.front(), {},
                                             "dependency cycle between " + list + " (use a temporal edge for feedback across executions)"));
            for (const u32 n : rest) {
                snap.nodes_[n].state = NodeState::Invalid;
                if (!remain.contains(n)) propagation.push_back(diag(Severity::Warning, "dependency-invalid", flat.nodes[n].path, {}, "not scheduled: it depends on a dependency cycle"));
            }
        }

        // ---- liveness ----
        std::vector<bool> live(N, false);
        {
            std::unordered_set<u32> only;
            for (const NodeId id : options.only_roots) {
                for (u32 n = 0; n < N; ++n) {
                    if (flat.nodes[n].source == id) only.insert(n);
                }
            }
            std::vector<u32> stack;
            u32 root_count = 0;
            for (u32 n = 0; n < N; ++n) {
                const PlannedNode &p = snap.nodes_[n];
                if (p.state != NodeState::Planned) continue;
                bool is_root;
                if (!options.only_roots.empty()) {
                    is_root = only.contains(n);
                } else {
                    is_root = p.decl.side_effect || flat.nodes[n].info.root ||
                              std::ranges::any_of(p.decl.pins, [](const PinDecl &pin) { return pin.direction == PinDirection::Output && pin.exported; });
                }
                if (is_root) {
                    live[n] = true;
                    stack.push_back(n);
                    ++root_count;
                }
            }
            if (root_count == 0 && N > 0) {
                snap.diagnostics_.push_back(diag(Severity::Warning, "no-roots", {}, {}, "nothing is marked as a side effect, root or export, so no node is scheduled"));
            }
            while (!stack.empty()) {
                const u32 n = stack.back();
                stack.pop_back();
                for (const u32 e : incoming[n]) {
                    if (!edge_active[e]) continue;
                    const u32 from = flat.edges[e].from;
                    if (!live[from] && snap.nodes_[from].state == NodeState::Planned) {
                        live[from] = true;
                        stack.push_back(from);
                    }
                }
            }
            for (u32 n = 0; n < N; ++n) {
                if (snap.nodes_[n].state == NodeState::Planned && !live[n]) snap.nodes_[n].state = NodeState::Culled;
            }
        }

        // ---- resources and bindings (topological order over live nodes) ----
        struct OutRef { u32 resource = ~0u; u32 version = 0; };
        std::vector<std::unordered_map<std::string, OutRef>> out_map(N);
        std::vector<PlannedResource> resources;
        std::map<std::pair<u32, u32>, u32> modifiers; // (resource, version read) -> modifying node
        struct PendingTemporal { u32 node, binding, edge; };
        std::vector<PendingTemporal> pending_temporal;
        const auto resolve_desc = [&](ResourceDesc desc, const std::string &path, const std::string &pin) {
            if (desc.kind == ResourceKind::Texture && !desc.texture.size_source.empty()) {
                const auto it = options.sizes.find(desc.texture.size_source);
                if (it == options.sizes.end()) {
                    snap.diagnostics_.push_back(diag(Severity::Warning, "unknown-size-source", path, pin, "size source '" + desc.texture.size_source + "' has no value; using the declared extent"));
                } else {
                    desc.texture.extent.width = std::max<u32>(1, static_cast<u32>(std::lround(it->second.width * desc.texture.size_scale)));
                    desc.texture.extent.height = std::max<u32>(1, static_cast<u32>(std::lround(it->second.height * desc.texture.size_scale)));
                    if (desc.texture.dimension == RHI::TextureDimension::Dim3D) desc.texture.extent.depth_or_layers = it->second.depth_or_layers;
                }
            }
            return desc;
        };
        for (const u32 n : topo) {
            PlannedNode &p = snap.nodes_[n];
            if (!live[n] || p.state != NodeState::Planned) continue;
            drop_invalid_inputs(n);
            if (p.state == NodeState::Invalid) continue;
            // Inputs.
            for (const PinDecl &pin : p.decl.pins) {
                if (pin.direction != PinDirection::Input) continue;
                bool any = false;
                for (const u32 e : incoming[n]) {
                    const FlatEdge &edge = flat.edges[e];
                    if (edge.to_pin != pin.name || !edge_active[e]) continue;
                    PlannedBinding b;
                    b.pin = pin.name;
                    b.direction = PinDirection::Input;
                    b.connected = true;
                    b.access = pin.access;
                    b.history_age = edge.temporal;
                    if (edge.temporal > 0) {
                        // The producer may sit later in the order (feedback): resolved once every output exists.
                        pending_temporal.push_back(PendingTemporal{n, static_cast<u32>(p.bindings.size()), e});
                    } else if (const auto it = out_map[edge.from].find(edge.from_pin); it != out_map[edge.from].end()) {
                        b.resource = it->second.resource;
                        b.version = it->second.version;
                    }
                    p.bindings.push_back(std::move(b));
                    any = true;
                }
                if (!any) {
                    PlannedBinding b;
                    b.pin = pin.name;
                    b.direction = PinDirection::Input;
                    b.access = pin.access;
                    p.bindings.push_back(std::move(b));
                }
            }
            // Outputs.
            for (const PinDecl &pin : p.decl.pins) {
                if (pin.direction != PinDirection::Output) continue;
                PlannedBinding b;
                b.pin = pin.name;
                b.direction = PinDirection::Output;
                b.connected = true;
                b.access = pin.access;
                bool placed = false;
                if (!pin.in_place_of.empty()) {
                    for (const PlannedBinding &in : p.bindings) {
                        if (in.direction == PinDirection::Input && in.pin == pin.in_place_of && in.connected && in.resource != ~0u) {
                            const auto key_pair = std::make_pair(in.resource, in.version);
                            if (modifiers.contains(key_pair)) {
                                p.state = NodeState::Invalid;
                                snap.diagnostics_.push_back(diag(Severity::Error, "in-place-conflict", p.path, pin.name,
                                                                 "another node already updates '" + resources[in.resource].name + "' in place from the same version"));
                            } else {
                                modifiers[key_pair] = n;
                                b.resource = in.resource;
                                b.version = in.version + 1;
                                resources[b.resource].versions = std::max(resources[b.resource].versions, b.version + 1);
                                placed = true;
                            }
                            break;
                        }
                    }
                }
                if (p.state == NodeState::Invalid) break;
                if (!placed) {
                    PlannedResource r;
                    r.index = static_cast<u32>(resources.size());
                    r.name = p.path + "." + pin.name;
                    r.desc = resolve_desc(pin.resource, p.path, pin.name);
                    r.producer = n;
                    r.exported = pin.exported;
                    b.resource = r.index;
                    b.version = 0;
                    resources.push_back(std::move(r));
                }
                if (pin.exported) resources[b.resource].exported = true;
                out_map[n][pin.name] = OutRef{b.resource, b.version};
                p.bindings.push_back(std::move(b));
            }
            if (p.state == NodeState::Invalid) p.bindings.clear();
        }

        // Temporal reads: bind to the producer's output and make it keep `depth + 1` copies.
        for (const PendingTemporal &t : pending_temporal) {
            PlannedNode &consumer = snap.nodes_[t.node];
            if (consumer.state != NodeState::Planned || t.binding >= consumer.bindings.size()) continue;
            const FlatEdge &edge = flat.edges[t.edge];
            const auto it = out_map[edge.from].find(edge.from_pin);
            if (it == out_map[edge.from].end()) continue;
            PlannedBinding &b = consumer.bindings[t.binding];
            b.resource = it->second.resource;
            b.version = it->second.version;
            PlannedResource &r = resources[b.resource];
            r.desc.history_depth = std::max(r.desc.history_depth, edge.temporal);
            r.desc.lifetime = Lifetime::Persistent;
            r.history_slots = r.desc.history_depth + 1;
        }

        // ---- dependencies (data + in-place anti-dependencies) ----
        for (u32 n = 0; n < N; ++n) {
            PlannedNode &p = snap.nodes_[n];
            if (!live[n] || p.state != NodeState::Planned) continue;
            for (const u32 e : incoming[n]) {
                const FlatEdge &edge = flat.edges[e];
                if (!edge_active[e] || edge.temporal != 0) continue;
                const u32 from = edge.from;
                if (live[from] && snap.nodes_[from].state == NodeState::Planned && std::ranges::find(p.dependencies, from) == p.dependencies.end()) p.dependencies.push_back(from);
            }
        }
        for (const auto &[ver_key, modifier] : modifiers) {
            if (snap.nodes_[modifier].state != NodeState::Planned) continue;
            for (u32 n = 0; n < N; ++n) {
                const PlannedNode &reader = snap.nodes_[n];
                if (n == modifier || !live[n] || reader.state != NodeState::Planned) continue;
                for (const PlannedBinding &b : reader.bindings) {
                    if (b.direction == PinDirection::Input && b.resource == ver_key.first && b.version == ver_key.second && b.history_age == 0) {
                        PlannedNode &m = snap.nodes_[modifier];
                        if (std::ranges::find(m.dependencies, n) == m.dependencies.end()) m.dependencies.push_back(n);
                        break;
                    }
                }
            }
        }

        // ---- order and levels ----
        std::vector<u32> scheduled_candidates;
        for (u32 n = 0; n < N; ++n) {
            if (live[n] && snap.nodes_[n].state == NodeState::Planned) scheduled_candidates.push_back(n);
        }
        {
            std::vector<u32> pending(N, 0);
            std::vector<std::vector<u32>> successors(N);
            for (const u32 n : scheduled_candidates) {
                for (const u32 d : snap.nodes_[n].dependencies) {
                    ++pending[n];
                    successors[d].push_back(n);
                }
            }
            std::priority_queue<u32, std::vector<u32>, std::greater<>> ready;
            for (const u32 n : scheduled_candidates) {
                if (pending[n] == 0) ready.push(n);
            }
            std::vector<u32> level(N, 0);
            while (!ready.empty()) {
                const u32 n = ready.top();
                ready.pop();
                snap.nodes_[n].order = static_cast<u32>(snap.order_.size());
                snap.order_.push_back(n);
                for (const u32 d : snap.nodes_[n].dependencies) level[n] = std::max(level[n], level[d] + 1);
                snap.nodes_[n].level = level[n];
                for (const u32 s : successors[n]) {
                    if (--pending[s] == 0) ready.push(s);
                }
            }
            if (snap.order_.size() != scheduled_candidates.size()) {
                std::vector<std::string> names;
                for (const u32 n : scheduled_candidates) {
                    if (snap.nodes_[n].order == ~0u) {
                        snap.nodes_[n].state = NodeState::Invalid;
                        names.push_back(snap.nodes_[n].path);
                    }
                }
                std::string list;
                for (usize i = 0; i < names.size() && i < 8; ++i) list += (i ? ", " : "") + names[i];
                snap.diagnostics_.push_back(diag(Severity::Error, "in-place-cycle", names.front(), {}, "an in-place update would have to run before a node that reads the older version it overwrites: " + list));
            }
        }
        const u32 M = static_cast<u32>(snap.order_.size());
        u32 max_level = 0;
        for (const u32 n : snap.order_) max_level = std::max(max_level, snap.nodes_[n].level);
        if (M > 0) {
            snap.levels_.assign(max_level + 1, {});
            for (const u32 n : snap.order_) snap.levels_[snap.nodes_[n].level].push_back(n);
        }

        // Nodes that did not make the schedule carry no bindings or dependencies.
        for (PlannedNode &p : snap.nodes_) {
            if (p.order == ~0u) {
                p.bindings.clear();
                p.dependencies.clear();
            }
        }

        // ---- queue assignment ----
        {
            std::vector<u32> graphics_in_level(snap.levels_.size(), 0);
            for (const u32 n : snap.order_) {
                const PlannedNode &p = snap.nodes_[n];
                if (is_gpu_graphics_kind(p.decl.kind)) ++graphics_in_level[p.level];
            }
            const Capabilities &caps = options.capabilities;
            for (const u32 n : snap.order_) {
                PlannedNode &p = snap.nodes_[n];
                p.uses_queue = p.decl.kind != NodeKind::Cpu;
                p.queue = RHI::QueueClass::Graphics;
                p.async_queue = false;
                if (!p.uses_queue) continue;
                switch (p.decl.kind) {
                    case NodeKind::Compute:
                        if (p.decl.queue == QueueHint::AsyncCompute && caps.async_compute) {
                            p.queue = RHI::QueueClass::Compute;
                        } else if (p.decl.queue == QueueHint::Any && options.auto_async_compute && caps.async_compute && graphics_in_level[p.level] > 0) {
                            p.queue = RHI::QueueClass::Compute;
                        } else if (p.decl.queue == QueueHint::Transfer && caps.transfer_queue) {
                            p.queue = RHI::QueueClass::Transfer;
                        }
                        break;
                    case NodeKind::Transfer:
                        if ((p.decl.queue == QueueHint::Transfer || p.decl.queue == QueueHint::Any) && caps.transfer_queue) p.queue = RHI::QueueClass::Transfer;
                        break;
                    default: break;
                }
                p.async_queue = p.queue != RHI::QueueClass::Graphics;
                if (p.async_queue) ++snap.stats_.async_nodes;
            }
            snap.batches_.assign(3, {});
            for (const u32 n : snap.order_) {
                const PlannedNode &p = snap.nodes_[n];
                if (p.uses_queue) snap.batches_[static_cast<usize>(p.queue) < 3 ? static_cast<usize>(p.queue) : 0].push_back(n);
            }
        }

        // ---- compact resources to those scheduled nodes touch; lifetimes ----
        {
            std::vector<u32> remap(resources.size(), ~0u);
            std::vector<PlannedResource> kept;
            for (const u32 n : snap.order_) {
                for (PlannedBinding &b : snap.nodes_[n].bindings) {
                    if (b.resource == ~0u) continue;
                    if (remap[b.resource] == ~0u) {
                        remap[b.resource] = static_cast<u32>(kept.size());
                        PlannedResource r = std::move(resources[b.resource]);
                        r.index = remap[b.resource];
                        kept.push_back(std::move(r));
                    }
                    b.resource = remap[b.resource];
                }
            }
            for (PlannedResource &r : kept) {
                if (r.producer != ~0u && snap.nodes_[r.producer].order == ~0u) r.producer = ~0u;
            }
            snap.resources_ = std::move(kept);
            for (const u32 n : snap.order_) {
                const i32 pos = static_cast<i32>(snap.nodes_[n].order);
                for (const PlannedBinding &b : snap.nodes_[n].bindings) {
                    if (b.resource == ~0u) continue;
                    PlannedResource &r = snap.resources_[b.resource];
                    if (r.first_use < 0 || pos < r.first_use) r.first_use = pos;
                    r.last_use = std::max(r.last_use, pos);
                    if (std::ranges::find(r.users, n) == r.users.end()) r.users.push_back(n);
                }
            }
        }

        // ---- aliasing ----
        {
            u64 without = 0, with = 0;
            std::vector<u32> candidates;
            for (const PlannedResource &r : snap.resources_) {
                if (r.desc.alias == AliasPolicy::Allowed && r.desc.lifetime == Lifetime::Transient && !r.exported && r.desc.history_depth == 0 && r.desc.kind != ResourceKind::Value &&
                    r.producer != ~0u && r.first_use >= 0) {
                    candidates.push_back(r.index);
                }
            }
            std::ranges::sort(candidates, [&](u32 a, u32 b) {
                const PlannedResource &ra = snap.resources_[a], &rb = snap.resources_[b];
                return ra.first_use != rb.first_use ? ra.first_use < rb.first_use : a < b;
            });
            const bool can_alias = options.alias_resources && M <= 20000 && candidates.size() > 1;
            std::vector<Bits> reach;
            if (can_alias) {
                reach.assign(M, Bits(M));
                std::vector<std::vector<u32>> succ(M);
                for (const u32 n : snap.order_) {
                    for (const u32 d : snap.nodes_[n].dependencies) {
                        if (snap.nodes_[d].order != ~0u) succ[snap.nodes_[d].order].push_back(snap.nodes_[n].order);
                    }
                }
                for (u32 pos = M; pos-- > 0;) {
                    for (const u32 s : succ[pos]) {
                        reach[pos].set(s);
                        reach[pos].merge(reach[s]);
                    }
                }
            }
            struct Group { ResourceDesc desc; std::vector<u32> res; i32 end = -1; std::vector<u32> last_users; };
            std::vector<Group> groups;
            for (const u32 ri : candidates) {
                PlannedResource &r = snap.resources_[ri];
                const u64 bytes = r.desc.estimated_bytes();
                without += bytes;
                bool joined = false;
                if (can_alias) {
                    const u32 producer_pos = snap.nodes_[r.producer].order;
                    for (Group &g : groups) {
                        if (g.end >= r.first_use || !g.desc.alias_compatible(r.desc)) continue;
                        const bool ordered = std::ranges::all_of(g.last_users, [&](u32 pos) { return reach[pos].test(producer_pos); });
                        if (!ordered) continue;
                        g.res.push_back(ri);
                        g.end = r.last_use;
                        g.last_users.clear();
                        for (const u32 user : r.users) g.last_users.push_back(snap.nodes_[user].order);
                        joined = true;
                        break;
                    }
                }
                if (!joined) {
                    Group g;
                    g.desc = r.desc;
                    g.res.push_back(ri);
                    g.end = r.last_use;
                    for (const u32 user : r.users) g.last_users.push_back(snap.nodes_[user].order);
                    groups.push_back(std::move(g));
                }
            }
            for (const Group &g : groups) {
                with += g.desc.estimated_bytes();
                if (g.res.size() < 2) continue;
                AliasGroup out;
                out.index = static_cast<u32>(snap.alias_groups_.size());
                out.desc = g.desc;
                out.resources = g.res;
                out.bytes = g.desc.estimated_bytes();
                for (const u32 ri : g.res) snap.resources_[ri].alias_group = out.index;
                snap.alias_groups_.push_back(std::move(out));
            }
            snap.stats_.bytes_without_aliasing = without;
            snap.stats_.bytes_with_aliasing = with;
        }

        // ---- barriers ----
        {
            struct Hist {
                u32 writer = ~0u;
                AccessKind writer_access = AccessKind::Token;
                std::vector<std::pair<u32, AccessKind>> readers;
                u32 current_class = 0;
                u32 current_node = ~0u;
                AccessKind current_access = AccessKind::Token;
            };
            std::vector<Hist> hist(snap.resources_.size());
            std::set<std::tuple<u32, u32, u32, u8, u8>> emitted;
            const auto emit = [&](u32 resource, u32 src, u32 dst, AccessKind sa, AccessKind da, Hazard h) {
                if (src == dst) return;
                if (!emitted.emplace(resource, src, dst, static_cast<u8>(sa), static_cast<u8>(da)).second) return;
                PlannedBarrier b;
                b.resource = resource;
                b.src_node = src;
                b.dst_node = dst;
                b.src_access = sa;
                b.dst_access = da;
                b.hazard = h;
                const PlannedNode &s = snap.nodes_[src];
                const PlannedNode &d = snap.nodes_[dst];
                b.cross_queue = s.uses_queue && d.uses_queue && s.queue != d.queue;
                snap.barriers_.push_back(b);
            };
            for (const u32 n : snap.order_) {
                for (const PlannedBinding &b : snap.nodes_[n].bindings) {
                    if (b.resource == ~0u || b.access == AccessKind::Token || b.history_age != 0) continue;
                    Hist &h = hist[b.resource];
                    const bool writes = access_writes(b.access);
                    const bool reads_too = b.access == AccessKind::StorageReadWrite || b.direction == PinDirection::Input;
                    if (!writes) {
                        if (h.writer != ~0u && h.writer != n) {
                            emit(b.resource, h.writer, n, h.writer_access, b.access, Hazard::ReadAfterWrite);
                        } else if (h.current_node != ~0u && h.current_node != n && h.current_class != 0 && access_layout_class(b.access) != 0 && access_layout_class(b.access) != h.current_class) {
                            emit(b.resource, h.current_node, n, h.current_access, b.access, Hazard::LayoutChange);
                        }
                        h.readers.emplace_back(n, b.access);
                    } else {
                        if (reads_too && h.writer != ~0u && h.writer != n && h.readers.empty()) emit(b.resource, h.writer, n, h.writer_access, b.access, Hazard::ReadAfterWrite);
                        for (const auto &[reader, access] : h.readers) emit(b.resource, reader, n, access, b.access, Hazard::WriteAfterRead);
                        if (h.readers.empty() && h.writer != ~0u && h.writer != n && !reads_too) emit(b.resource, h.writer, n, h.writer_access, b.access, Hazard::WriteAfterWrite);
                        h.writer = n;
                        h.writer_access = b.access;
                        h.readers.clear();
                    }
                    h.current_class = access_layout_class(b.access);
                    h.current_node = n;
                    h.current_access = b.access;
                }
            }
            snap.stats_.barriers = static_cast<u32>(snap.barriers_.size());
        }

        // ---- cross-queue syncs (timeline semaphore points, reduced) ----
        {
            // covered[wait_queue][signal_queue] = highest signal position already waited on by an earlier node of the waiting queue.
            i64 covered[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}};
            struct Candidate { u32 signal, wait; };
            std::vector<Candidate> kept;
            for (const u32 n : snap.order_) {
                const PlannedNode &w = snap.nodes_[n];
                if (!w.uses_queue) continue;
                i64 best[3] = {-1, -1, -1};
                u32 best_node[3] = {~0u, ~0u, ~0u};
                for (const u32 d : w.dependencies) {
                    const PlannedNode &s = snap.nodes_[d];
                    if (!s.uses_queue || s.queue == w.queue) continue;
                    const usize sq = static_cast<usize>(s.queue);
                    if (static_cast<i64>(s.order) > best[sq]) {
                        best[sq] = s.order;
                        best_node[sq] = d;
                    }
                }
                for (usize sq = 0; sq < 3; ++sq) {
                    if (best_node[sq] == ~0u) continue;
                    i64 &c = covered[static_cast<usize>(w.queue)][sq];
                    if (best[sq] <= c) continue;
                    c = best[sq];
                    kept.push_back(Candidate{best_node[sq], n});
                }
            }
            // Timeline values: rank of the signalling node among the signals of its queue, in queue order.
            std::map<u32, u64> value_of;
            for (usize q = 0; q < 3; ++q) {
                std::set<u32> signalers;
                for (const Candidate &c : kept) {
                    if (static_cast<usize>(snap.nodes_[c.signal].queue) == q) signalers.insert(snap.nodes_[c.signal].order);
                }
                u64 value = 0;
                for (const u32 pos : signalers) value_of[snap.order_[pos]] = ++value;
            }
            for (const Candidate &c : kept) {
                const PlannedNode &s = snap.nodes_[c.signal];
                const PlannedNode &w = snap.nodes_[c.wait];
                snap.syncs_.push_back(QueueSync{c.signal, c.wait, s.queue, w.queue, value_of[c.signal]});
            }
            snap.stats_.queue_syncs = static_cast<u32>(snap.syncs_.size());
        }

        // ---- finish ----
        for (const Diagnostic &d : propagation) snap.diagnostics_.push_back(d);
        for (u32 n = 0; n < N; ++n) {
            for (const Diagnostic &d : node_diags[n]) snap.diagnostics_.push_back(d);
        }
        snap.stats_.nodes = N;
        snap.stats_.scheduled = M;
        for (const PlannedNode &p : snap.nodes_) {
            snap.stats_.culled += p.state == NodeState::Culled ? 1 : 0;
            snap.stats_.invalid += p.state == NodeState::Invalid ? 1 : 0;
        }
        snap.stats_.levels = static_cast<u32>(snap.levels_.size());
        snap.stats_.alias_groups = static_cast<u32>(snap.alias_groups_.size());
        u64 plan = hash_combine(M, snap.resources_.size());
        for (const u32 n : snap.order_) {
            const PlannedNode &p = snap.nodes_[n];
            plan = hash_combine(plan, hash_string(p.path));
            plan = hash_combine(plan, p.level);
            plan = hash_combine(plan, static_cast<u64>(p.queue) + (p.uses_queue ? 10 : 0));
            for (const PlannedBinding &b : p.bindings) plan = hash_combine(plan, hash_combine(b.resource, hash_combine(b.version, static_cast<u64>(b.access))));
        }
        for (const PlannedResource &r : snap.resources_) plan = hash_combine(plan, hash_combine(r.desc.hash(), r.alias_group));
        for (const PlannedBarrier &b : snap.barriers_) plan = hash_combine(plan, hash_combine(b.resource, hash_combine(b.src_node, b.dst_node)));
        for (const QueueSync &s : snap.syncs_) plan = hash_combine(plan, hash_combine(s.signal_node, hash_combine(s.wait_node, s.value)));
        snap.plan_hash_ = plan;
        return snapshot;
    }

} // namespace SFT::Renderer::Graph
