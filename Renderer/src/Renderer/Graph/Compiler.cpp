#include <Renderer/Graph/Compiler.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <queue>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace SFT::Renderer::Graph {

    namespace {

        [[nodiscard]] Diagnostic diag(Severity severity, UString code, UString node, UString pin, UString message) {
            return Diagnostic{severity, std::move(code), std::move(node), std::move(pin), std::move(message)};
        }

        // ---- flattening --------------------------------------------------------------------------------------------------------------

        struct FlatNode {
            NodeInfo info;
            UString path;
            NodeId source{};
        };

        struct FlatEdge {
            u32 from = 0;
            UString from_pin;
            u32 to = 0;
            UString to_pin;
            u32 temporal = 0;
        };

        struct Endpoint {
            u32 flat = ~0u;
            UString pin;
        };

        struct Flat {
            std::vector<FlatNode> nodes;
            std::vector<FlatEdge> edges;
            std::vector<Diagnostic> diagnostics;
        };

        struct NodeMap {
            std::unordered_map<u32, u32> flat_of;
            std::unordered_map<u32, std::unordered_map<UString, Endpoint>> exposure_in;
            std::unordered_map<u32, std::unordered_map<UString, Endpoint>> exposure_out;
        };

        [[nodiscard]] std::optional<Endpoint> resolve_endpoint(const NodeMap &map, u32 node_index, const UString &pin, PinDirection direction) {
            if (const auto it = map.flat_of.find(node_index); it != map.flat_of.end()) return Endpoint{it->second, pin};
            const auto &exposures = direction == PinDirection::Input ? map.exposure_in : map.exposure_out;
            const auto outer = exposures.find(node_index);
            if (outer == exposures.end()) return std::nullopt;
            const auto it = outer->second.find(pin);
            if (it == outer->second.end()) return std::nullopt;
            return it->second;
        }

        NodeMap flatten(const GraphView &view, const UString &prefix, bool top, int depth, Flat &out) {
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

    const PlannedNode *GraphSnapshot::find(const ustr &path) const noexcept {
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

    UString GraphSnapshot::describe() const {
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
            s << "barrier res " << b.resource << ' ' << (b.src_node == ~0u ? UString{"<none>"} : nodes_[b.src_node].path) << '(' << access_name(b.src_access) << ") -> " << nodes_[b.dst_node].path << '('
              << access_name(b.dst_access) << ')' << (b.cross_queue ? " cross-queue" : "") << '\n';
        }
        for (const Diagnostic &d : diagnostics_) {
            s << (d.severity == Severity::Error ? "error " : d.severity == Severity::Warning ? "warning " : "info ") << d.code << ' ' << d.node << ' ' << d.message << '\n';
        }
        return s.str();
    }

    UString GraphSnapshot::to_dot() const {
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

    /// One compilation. Each phase of the pipeline is a method that reads what earlier phases produced and fills in its own part of the
    /// snapshot, so a new pass can be added by writing one method and calling it from `run()`.
    class GraphCompiler::Session {
      public:
        Session(const GraphDefinition &definition, const CompileOptions &options, const std::shared_ptr<const GraphSnapshot> &previous)
            : view_(definition.view()), options_(options), previous_(previous) {}

        [[nodiscard]] std::shared_ptr<const GraphSnapshot> run() {
            (void)flatten(view_, {}, true, 0, flat_);
            node_count_ = static_cast<u32>(flat_.nodes.size());
            caps_hash_ = options_.capabilities.hash();

            build_adjacency();
            order_topologically();
            compute_structural_keys();

            const u64 input_hash = fingerprint_input();
            if (previous_ && previous_->input_hash_ == input_hash) return reuse_previous();

            begin_snapshot(input_hash);
            analyze_nodes();
            build_node_table();
            invalidate_nodes_with_dead_inputs();
            report_cycles();
            compute_liveness();
            bind_resources();
            compute_dependencies();
            schedule();
            clear_unscheduled_nodes();
            assign_queues();
            compact_resources();
            alias_resources();
            plan_barriers();
            plan_queue_syncs();
            finish();
            return snapshot_;
        }

      private:
        /// Where a node's output pin lives: the resource and the version of it that the pin publishes.
        struct OutRef {
            u32 resource = ~0u;
            u32 version = 0;
        };
        /// A temporal read whose producer may come later in the order; resolved once every output exists.
        struct PendingTemporal {
            u32 node, binding, edge;
        };

        [[nodiscard]] static UString join_names(const std::vector<UString> &names, usize limit) {
            UString list;
            for (usize i = 0; i < names.size() && i < limit; ++i) {
                if (i != 0) list += ", ";
                list += names[i];
            }
            return list;
        }

        [[nodiscard]] bool node_is_planned(u32 n) const { return snap_->nodes_[n].state == NodeState::Planned; }
        [[nodiscard]] bool node_is_scheduled_candidate(u32 n) const { return live_[n] && node_is_planned(n); }

        // ---- graph shape ----------------------------------------------------------------------------------------------------------

        /// Same-execution edges order things; temporal edges only carry data across executions.
        void build_adjacency() {
            incoming_.assign(node_count_, {});
            outgoing_.assign(node_count_, {});
            for (u32 e = 0; e < flat_.edges.size(); ++e) {
                incoming_[flat_.edges[e].to].push_back(e);
                outgoing_[flat_.edges[e].from].push_back(e);
            }
        }

        /// Kahn's algorithm over the whole graph, smallest index first. Whatever it cannot order is in or downstream of a cycle.
        void order_topologically() {
            std::vector<u32> indegree(node_count_, 0);
            for (const FlatEdge &e : flat_.edges) {
                if (e.temporal == 0) ++indegree[e.to];
            }
            std::priority_queue<u32, std::vector<u32>, std::greater<>> ready;
            for (u32 n = 0; n < node_count_; ++n) {
                if (indegree[n] == 0) ready.push(n);
            }
            while (!ready.empty()) {
                const u32 n = ready.top();
                ready.pop();
                topo_.push_back(n);
                for (const u32 e : outgoing_[n]) {
                    if (flat_.edges[e].temporal == 0 && --indegree[flat_.edges[e].to] == 0) ready.push(flat_.edges[e].to);
                }
            }
            in_topo_.assign(node_count_, false);
            for (const u32 n : topo_) in_topo_[n] = true;
        }

        // ---- structural keys and the whole-input fingerprint ----------------------------------------------------------------------

        /// A node's key covers its own declaration plus everything upstream of it, so equal keys mean equal analysis.
        void compute_key(u32 n) {
            const FlatNode &fn = flat_.nodes[n];
            u64 h = hash_combine(hash_string(fn.info.type), fn.info.config ? fn.info.config->hash() : 0);
            h = hash_combine(h, fn.info.decl.signature_hash());
            h = hash_combine(h, fn.info.revision);
            h = hash_combine(h, fn.info.root ? 1u : 0u);
            h = hash_combine(h, caps_hash_);
            std::vector<u64> ups;
            for (const u32 e : incoming_[n]) {
                const FlatEdge &edge = flat_.edges[e];
                u64 u = hash_combine(hash_string(edge.to_pin), hash_string(edge.from_pin));
                u = hash_combine(u, key_[edge.from]);
                u = hash_combine(u, edge.temporal);
                ups.push_back(u);
            }
            std::ranges::sort(ups);
            for (const u64 u : ups) h = hash_combine(h, u);
            key_[n] = h;
        }

        void compute_structural_keys() {
            key_.assign(node_count_, 0);
            for (const u32 n : topo_) compute_key(n);
            for (u32 n = 0; n < node_count_; ++n) {
                if (!in_topo_[n]) compute_key(n);
            }
        }

        [[nodiscard]] u64 fingerprint_input() const {
            u64 input_hash = hash_combine(caps_hash_, options_.alias_resources ? 1u : 0u);
            input_hash = hash_combine(input_hash, options_.auto_async_compute ? 1u : 0u);
            for (const auto &[name, extent] : options_.sizes) {
                input_hash = hash_combine(input_hash, hash_string(name));
                input_hash = hash_combine(input_hash, hash_combine(extent.width, hash_combine(extent.height, extent.depth_or_layers)));
            }
            for (const NodeId id : options_.only_roots) input_hash = hash_combine(input_hash, hash_combine(id.index, id.generation));
            for (u32 n = 0; n < node_count_; ++n) input_hash = hash_combine(input_hash, hash_combine(hash_string(flat_.nodes[n].path), key_[n]));
            input_hash = hash_combine(input_hash, flat_.nodes.size());
            input_hash = hash_combine(input_hash, flat_.edges.size());
            return input_hash;
        }

        /// Identical input: the previous snapshot, re-stamped with this definition's revision.
        [[nodiscard]] std::shared_ptr<const GraphSnapshot> reuse_previous() const {
            auto same = std::make_shared<GraphSnapshot>(*previous_);
            same->stats_.unchanged = true;
            same->stats_.reused_nodes = same->stats_.nodes;
            same->stats_.recompiled_nodes = 0;
            same->definition_revision_ = view_.revision;
            return same;
        }

        void begin_snapshot(u64 input_hash) {
            snapshot_ = std::make_shared<GraphSnapshot>();
            snap_ = snapshot_.get();
            snap_->definition_revision_ = view_.revision;
            snap_->input_hash_ = input_hash;
            snap_->diagnostics_ = std::move(flat_.diagnostics);
            snap_->nodes_.resize(node_count_);
            node_diags_.assign(node_count_, {});
        }

        // ---- per-node analysis (cached by structural key) -------------------------------------------------------------------------

        void check_pin_declarations(const FlatNode &fn, std::vector<Diagnostic> &out) const {
            const NodeDecl &decl = fn.info.decl;
            std::unordered_set<UString> seen;
            for (const PinDecl &pin : decl.pins) {
                if (!seen.insert((pin.direction == PinDirection::Input ? UString{"i:"} : UString{"o:"}) + pin.name).second) {
                    out.push_back(diag(Severity::Error, "duplicate-pin", fn.path, pin.name, std::format("the node declares pin '{}' twice", pin.name)));
                }
                if (pin.direction == PinDirection::Output && !pin.in_place_of.empty()) {
                    const PinDecl *src = decl.find_pin(pin.in_place_of, PinDirection::Input);
                    if (src == nullptr || src->type != pin.type) {
                        out.push_back(diag(Severity::Error, "bad-in-place", fn.path, pin.name,
                                           std::format("'{}' updates input '{}' in place, which is missing or of another type", pin.name, pin.in_place_of)));
                    }
                }
            }
        }

        void check_backend_support(const FlatNode &fn, std::vector<Diagnostic> &out) const {
            const NodeDecl &decl = fn.info.decl;
            for (const UString &feature : decl.required_features) {
                if (!options_.capabilities.supports(feature)) {
                    out.push_back(diag(Severity::Error, "unsupported-feature", fn.path, {}, std::format("the backend does not support '{}'", feature)));
                }
            }
            if (!decl.queue_required) return;
            if (decl.queue == QueueHint::AsyncCompute && !options_.capabilities.async_compute) {
                out.push_back(diag(Severity::Error, "queue-unavailable", fn.path, {}, "the node requires the async compute queue, which this backend does not have"));
            } else if (decl.queue == QueueHint::Transfer && !options_.capabilities.transfer_queue) {
                out.push_back(diag(Severity::Error, "queue-unavailable", fn.path, {}, "the node requires a transfer queue, which this backend does not have"));
            }
        }

        /// Checks one connection into `pin` against what its producer declares.
        void check_connection(const FlatNode &fn, const PinDecl &pin, const FlatEdge &edge, std::vector<Diagnostic> &out) const {
            const FlatNode &producer = flat_.nodes[edge.from];
            const PinDecl *prod = producer.info.decl.find_pin(edge.from_pin, PinDirection::Output);
            if (prod == nullptr) {
                out.push_back(diag(Severity::Error, "unknown-pin", fn.path, pin.name,
                                   std::format("connected to '{}' on '{}', which has no such output", edge.from_pin, producer.path)));
                return;
            }
            if (prod->type != pin.type && std::ranges::find(pin.accepts, prod->type) == pin.accepts.end()) {
                out.push_back(diag(Severity::Error, "type-mismatch", fn.path, pin.name,
                                   std::format("'{}' takes {} but is fed {} from '{}'", pin.name, pin.type, prod->type, producer.path)));
            }
            if (prod->resource.kind == ResourceKind::Texture && pin.required_texture_usage != RHI::TextureUsage::None &&
                (static_cast<u32>(prod->resource.texture.usage) & static_cast<u32>(pin.required_texture_usage)) != static_cast<u32>(pin.required_texture_usage)) {
                out.push_back(diag(Severity::Error, "usage-mismatch", fn.path, pin.name,
                                   std::format("the producer '{}' does not declare the texture usage this input needs", producer.path)));
            }
            if (prod->resource.kind == ResourceKind::Buffer && pin.required_buffer_usage != RHI::BufferUsage::None &&
                (static_cast<u32>(prod->resource.buffer.usage) & static_cast<u32>(pin.required_buffer_usage)) != static_cast<u32>(pin.required_buffer_usage)) {
                out.push_back(diag(Severity::Error, "usage-mismatch", fn.path, pin.name,
                                   std::format("the producer '{}' does not declare the buffer usage this input needs", producer.path)));
            }
        }

        void check_input_connections(u32 n, std::vector<Diagnostic> &out) const {
            const FlatNode &fn = flat_.nodes[n];
            for (const PinDecl &pin : fn.info.decl.pins) {
                if (pin.direction != PinDirection::Input) continue;
                u32 drivers = 0;
                for (const u32 e : incoming_[n]) {
                    const FlatEdge &edge = flat_.edges[e];
                    if (edge.to_pin != pin.name) continue;
                    ++drivers;
                    check_connection(fn, pin, edge, out);
                }
                if (drivers == 0 && !pin.optional) out.push_back(diag(Severity::Error, "missing-input", fn.path, pin.name, std::format("required input '{}' is not connected", pin.name)));
                if (drivers > 1 && !pin.multi) out.push_back(diag(Severity::Error, "multiple-drivers", fn.path, pin.name, std::format("input '{}' has more than one connection", pin.name)));
            }
        }

        [[nodiscard]] std::vector<Diagnostic> analyze_node(u32 n) const {
            std::vector<Diagnostic> out;
            const FlatNode &fn = flat_.nodes[n];
            check_pin_declarations(fn, out);
            check_backend_support(fn, out);
            check_input_connections(n, out);
            return out;
        }

        /// Analyzes every node, reusing the previous snapshot's diagnostics wherever the node's structural key is unchanged.
        void analyze_nodes() {
            std::unordered_map<UString, GraphSnapshot::CachedAnalysis> new_cache;
            for (u32 n = 0; n < node_count_; ++n) {
                const UString &path = flat_.nodes[n].path;
                const auto cached = previous_ ? previous_->cache_.find(path) : std::unordered_map<UString, GraphSnapshot::CachedAnalysis>::const_iterator{};
                if (previous_ && cached != previous_->cache_.end() && cached->second.key == key_[n]) {
                    node_diags_[n] = cached->second.diagnostics;
                    ++snap_->stats_.reused_nodes;
                } else {
                    node_diags_[n] = analyze_node(n);
                    ++snap_->stats_.recompiled_nodes;
                }
                new_cache[path] = GraphSnapshot::CachedAnalysis{key_[n], node_diags_[n]};
            }
            snap_->cache_ = std::move(new_cache);
        }

        void build_node_table() {
            for (u32 n = 0; n < node_count_; ++n) {
                PlannedNode &p = snap_->nodes_[n];
                const FlatNode &fn = flat_.nodes[n];
                p.index = n;
                p.source = fn.source;
                p.path = fn.path;
                p.type = fn.info.type;
                p.node_type = fn.info.node_type;
                p.config = fn.info.config;
                p.decl = fn.info.decl;
                p.one_shot = fn.info.one_shot;
                p.key = key_[n];
                const bool has_error = std::ranges::any_of(node_diags_[n], [](const Diagnostic &d) { return d.severity == Severity::Error; });
                p.state = has_error ? NodeState::Invalid : NodeState::Planned;
            }
            edge_active_.assign(flat_.edges.size(), true);
        }

        // ---- invalid-node propagation and cycles ----------------------------------------------------------------------------------

        /// Drops the edges fed by invalid producers; a node left with no live driver on a required input becomes invalid too.
        void drop_invalid_inputs(u32 n) {
            PlannedNode &p = snap_->nodes_[n];
            for (const PinDecl &pin : p.decl.pins) {
                if (pin.direction != PinDirection::Input) continue;
                u32 live_edges = 0, total = 0;
                for (const u32 e : incoming_[n]) {
                    if (flat_.edges[e].to_pin != pin.name || !edge_active_[e]) continue;
                    ++total;
                    if (snap_->nodes_[flat_.edges[e].from].state == NodeState::Invalid) edge_active_[e] = false;
                    else ++live_edges;
                }
                if (live_edges == 0 && total > 0 && !pin.optional && p.state != NodeState::Invalid) {
                    p.state = NodeState::Invalid;
                    propagation_.push_back(diag(Severity::Warning, "dependency-invalid", p.path, pin.name, std::format("not scheduled: the node feeding '{}' is invalid", pin.name)));
                }
            }
        }

        void invalidate_nodes_with_dead_inputs() {
            for (const u32 n : topo_) drop_invalid_inputs(n);
        }

        /// The nodes Kahn's algorithm left over that sit on a cycle themselves, not merely downstream of one: strips nodes with no
        /// outgoing edge inside the remainder until only cycle members are left.
        [[nodiscard]] std::unordered_set<u32> cycle_members(const std::vector<u32> &rest) const {
            std::unordered_set<u32> remain(rest.begin(), rest.end());
            for (bool changed = true; changed;) {
                changed = false;
                for (auto it = remain.begin(); it != remain.end();) {
                    bool has_out = false;
                    for (const u32 e : outgoing_[*it]) {
                        if (flat_.edges[e].temporal == 0 && remain.contains(flat_.edges[e].to)) has_out = true;
                    }
                    if (!has_out) { it = remain.erase(it); changed = true; } else ++it;
                }
            }
            return remain;
        }

        void report_cycles() {
            if (topo_.size() == node_count_) return;
            std::vector<u32> rest;
            for (u32 n = 0; n < node_count_; ++n) {
                if (!in_topo_[n]) rest.push_back(n);
            }
            const std::unordered_set<u32> remain = cycle_members(rest);
            std::vector<UString> names;
            for (const u32 n : remain) names.push_back(flat_.nodes[n].path);
            std::ranges::sort(names);
            UString list = join_names(names, 8);
            if (names.size() > 8) list += ", ...";
            snap_->diagnostics_.push_back(diag(Severity::Error, "cycle", names.empty() ? UString{} : names.front(), {},
                                               std::format("dependency cycle between {} (use a temporal edge for feedback across executions)", list)));
            for (const u32 n : rest) {
                snap_->nodes_[n].state = NodeState::Invalid;
                if (!remain.contains(n)) propagation_.push_back(diag(Severity::Warning, "dependency-invalid", flat_.nodes[n].path, {}, "not scheduled: it depends on a dependency cycle"));
            }
        }

        // ---- liveness -------------------------------------------------------------------------------------------------------------

        /// Whether node `n` is a root: explicitly chosen via `only_roots`, or a side effect / root / exporter.
        [[nodiscard]] bool is_root(u32 n, const std::unordered_set<u32> &only) const {
            if (!options_.only_roots.empty()) return only.contains(n);
            const PlannedNode &p = snap_->nodes_[n];
            return p.decl.side_effect || flat_.nodes[n].info.root ||
                   std::ranges::any_of(p.decl.pins, [](const PinDecl &pin) { return pin.direction == PinDirection::Output && pin.exported; });
        }

        /// Marks everything a root depends on live (walking active edges) and culls the planned nodes nothing needs.
        void compute_liveness() {
            live_.assign(node_count_, false);
            std::unordered_set<u32> only;
            for (const NodeId id : options_.only_roots) {
                for (u32 n = 0; n < node_count_; ++n) {
                    if (flat_.nodes[n].source == id) only.insert(n);
                }
            }
            std::vector<u32> stack;
            for (u32 n = 0; n < node_count_; ++n) {
                if (!node_is_planned(n) || !is_root(n, only)) continue;
                live_[n] = true;
                stack.push_back(n);
            }
            if (stack.empty() && node_count_ > 0) {
                snap_->diagnostics_.push_back(diag(Severity::Warning, "no-roots", {}, {}, "nothing is marked as a side effect, root or export, so no node is scheduled"));
            }
            while (!stack.empty()) {
                const u32 n = stack.back();
                stack.pop_back();
                for (const u32 e : incoming_[n]) {
                    if (!edge_active_[e]) continue;
                    const u32 from = flat_.edges[e].from;
                    if (!live_[from] && node_is_planned(from)) {
                        live_[from] = true;
                        stack.push_back(from);
                    }
                }
            }
            for (u32 n = 0; n < node_count_; ++n) {
                if (node_is_planned(n) && !live_[n]) snap_->nodes_[n].state = NodeState::Culled;
            }
        }

        // ---- resources and bindings (topological order over live nodes) -----------------------------------------------------------

        /// The declared resource description with its extent taken from the named size source, if it has one.
        [[nodiscard]] ResourceDesc resolve_desc(ResourceDesc desc, const UString &path, const UString &pin) {
            if (desc.kind != ResourceKind::Texture || desc.texture.size_source.empty()) return desc;
            const auto it = options_.sizes.find(desc.texture.size_source);
            if (it == options_.sizes.end()) {
                snap_->diagnostics_.push_back(diag(Severity::Warning, "unknown-size-source", path, pin,
                                                   std::format("size source '{}' has no value; using the declared extent", desc.texture.size_source)));
                return desc;
            }
            desc.texture.extent.width = std::max<u32>(1, static_cast<u32>(std::lround(it->second.width * desc.texture.size_scale)));
            desc.texture.extent.height = std::max<u32>(1, static_cast<u32>(std::lround(it->second.height * desc.texture.size_scale)));
            if (desc.texture.dimension == RHI::TextureDimension::Dim3D) desc.texture.extent.depth_or_layers = it->second.depth_or_layers;
            return desc;
        }

        void bind_inputs(u32 n, PlannedNode &p) {
            for (const PinDecl &pin : p.decl.pins) {
                if (pin.direction != PinDirection::Input) continue;
                bool any = false;
                for (const u32 e : incoming_[n]) {
                    const FlatEdge &edge = flat_.edges[e];
                    if (edge.to_pin != pin.name || !edge_active_[e]) continue;
                    PlannedBinding b;
                    b.pin = pin.name;
                    b.direction = PinDirection::Input;
                    b.connected = true;
                    b.access = pin.access;
                    b.history_age = edge.temporal;
                    if (edge.temporal > 0) {
                        pending_temporal_.push_back(PendingTemporal{n, static_cast<u32>(p.bindings.size()), e});
                    } else if (const auto it = out_map_[edge.from].find(edge.from_pin); it != out_map_[edge.from].end()) {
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
        }

        /// Tries to make output `pin` update its `in_place_of` input's resource as the next version; marks the node invalid if another
        /// node already updates that version in place. Returns whether the output was placed on the input's resource.
        [[nodiscard]] bool bind_output_in_place(u32 n, PlannedNode &p, const PinDecl &pin, PlannedBinding &b) {
            for (const PlannedBinding &in : p.bindings) {
                if (in.direction != PinDirection::Input || in.pin != pin.in_place_of || !in.connected || in.resource == ~0u) continue;
                const auto key_pair = std::make_pair(in.resource, in.version);
                if (modifiers_.contains(key_pair)) {
                    p.state = NodeState::Invalid;
                    snap_->diagnostics_.push_back(diag(Severity::Error, "in-place-conflict", p.path, pin.name,
                                                       std::format("another node already updates '{}' in place from the same version", resources_[in.resource].name)));
                    return false;
                }
                modifiers_[key_pair] = n;
                b.resource = in.resource;
                b.version = in.version + 1;
                resources_[b.resource].versions = std::max(resources_[b.resource].versions, b.version + 1);
                return true;
            }
            return false;
        }

        void bind_outputs(u32 n, PlannedNode &p) {
            for (const PinDecl &pin : p.decl.pins) {
                if (pin.direction != PinDirection::Output) continue;
                PlannedBinding b;
                b.pin = pin.name;
                b.direction = PinDirection::Output;
                b.connected = true;
                b.access = pin.access;
                const bool placed = !pin.in_place_of.empty() && bind_output_in_place(n, p, pin, b);
                if (p.state == NodeState::Invalid) break;
                if (!placed) {
                    PlannedResource r;
                    r.index = static_cast<u32>(resources_.size());
                    r.name = std::format("{}.{}", p.path, pin.name);
                    r.desc = resolve_desc(pin.resource, p.path, pin.name);
                    r.producer = n;
                    r.exported = pin.exported;
                    b.resource = r.index;
                    b.version = 0;
                    resources_.push_back(std::move(r));
                }
                if (pin.exported) resources_[b.resource].exported = true;
                out_map_[n][pin.name] = OutRef{b.resource, b.version};
                p.bindings.push_back(std::move(b));
            }
        }

        /// Temporal reads bind to the producer's output and make it keep `depth + 1` copies.
        void resolve_temporal_reads() {
            for (const PendingTemporal &t : pending_temporal_) {
                PlannedNode &consumer = snap_->nodes_[t.node];
                if (consumer.state != NodeState::Planned || t.binding >= consumer.bindings.size()) continue;
                const FlatEdge &edge = flat_.edges[t.edge];
                const auto it = out_map_[edge.from].find(edge.from_pin);
                if (it == out_map_[edge.from].end()) continue;
                PlannedBinding &b = consumer.bindings[t.binding];
                b.resource = it->second.resource;
                b.version = it->second.version;
                PlannedResource &r = resources_[b.resource];
                r.desc.history_depth = std::max(r.desc.history_depth, edge.temporal);
                r.desc.lifetime = Lifetime::Persistent;
                r.history_slots = r.desc.history_depth + 1;
            }
        }

        void bind_resources() {
            out_map_.assign(node_count_, {});
            for (const u32 n : topo_) {
                PlannedNode &p = snap_->nodes_[n];
                if (!node_is_scheduled_candidate(n)) continue;
                drop_invalid_inputs(n);
                if (p.state == NodeState::Invalid) continue;
                bind_inputs(n, p);
                bind_outputs(n, p);
                if (p.state == NodeState::Invalid) p.bindings.clear();
            }
            resolve_temporal_reads();
        }

        // ---- dependencies (data + in-place anti-dependencies) ---------------------------------------------------------------------

        void compute_data_dependencies() {
            for (u32 n = 0; n < node_count_; ++n) {
                PlannedNode &p = snap_->nodes_[n];
                if (!node_is_scheduled_candidate(n)) continue;
                for (const u32 e : incoming_[n]) {
                    const FlatEdge &edge = flat_.edges[e];
                    if (!edge_active_[e] || edge.temporal != 0) continue;
                    const u32 from = edge.from;
                    if (node_is_scheduled_candidate(from) && std::ranges::find(p.dependencies, from) == p.dependencies.end()) p.dependencies.push_back(from);
                }
            }
        }

        /// An in-place modifier must run after every reader of the version it overwrites.
        void compute_in_place_dependencies() {
            for (const auto &[ver_key, modifier] : modifiers_) {
                if (!node_is_planned(modifier)) continue;
                for (u32 n = 0; n < node_count_; ++n) {
                    const PlannedNode &reader = snap_->nodes_[n];
                    if (n == modifier || !live_[n] || reader.state != NodeState::Planned) continue;
                    for (const PlannedBinding &b : reader.bindings) {
                        if (b.direction == PinDirection::Input && b.resource == ver_key.first && b.version == ver_key.second && b.history_age == 0) {
                            PlannedNode &m = snap_->nodes_[modifier];
                            if (std::ranges::find(m.dependencies, n) == m.dependencies.end()) m.dependencies.push_back(n);
                            break;
                        }
                    }
                }
            }
        }

        void compute_dependencies() {
            compute_data_dependencies();
            compute_in_place_dependencies();
        }

        // ---- order and levels -----------------------------------------------------------------------------------------------------

        /// Kahn over the dependencies of the scheduled candidates, assigning each node its position and level. Candidates the order
        /// cannot reach are an in-place cycle and become invalid.
        void schedule() {
            std::vector<u32> candidates;
            for (u32 n = 0; n < node_count_; ++n) {
                if (node_is_scheduled_candidate(n)) candidates.push_back(n);
            }
            std::vector<u32> pending(node_count_, 0);
            std::vector<std::vector<u32>> successors(node_count_);
            for (const u32 n : candidates) {
                for (const u32 d : snap_->nodes_[n].dependencies) {
                    ++pending[n];
                    successors[d].push_back(n);
                }
            }
            std::priority_queue<u32, std::vector<u32>, std::greater<>> ready;
            for (const u32 n : candidates) {
                if (pending[n] == 0) ready.push(n);
            }
            std::vector<u32> level(node_count_, 0);
            while (!ready.empty()) {
                const u32 n = ready.top();
                ready.pop();
                snap_->nodes_[n].order = static_cast<u32>(snap_->order_.size());
                snap_->order_.push_back(n);
                for (const u32 d : snap_->nodes_[n].dependencies) level[n] = std::max(level[n], level[d] + 1);
                snap_->nodes_[n].level = level[n];
                for (const u32 s : successors[n]) {
                    if (--pending[s] == 0) ready.push(s);
                }
            }
            if (snap_->order_.size() != candidates.size()) report_in_place_cycle(candidates);
            group_into_levels();
        }

        void report_in_place_cycle(const std::vector<u32> &candidates) {
            std::vector<UString> names;
            for (const u32 n : candidates) {
                if (snap_->nodes_[n].order == ~0u) {
                    snap_->nodes_[n].state = NodeState::Invalid;
                    names.push_back(snap_->nodes_[n].path);
                }
            }
            snap_->diagnostics_.push_back(diag(Severity::Error, "in-place-cycle", names.front(), {},
                                               std::format("an in-place update would have to run before a node that reads the older version it overwrites: {}", join_names(names, 8))));
        }

        void group_into_levels() {
            u32 max_level = 0;
            for (const u32 n : snap_->order_) max_level = std::max(max_level, snap_->nodes_[n].level);
            if (snap_->order_.empty()) return;
            snap_->levels_.assign(max_level + 1, {});
            for (const u32 n : snap_->order_) snap_->levels_[snap_->nodes_[n].level].push_back(n);
        }

        /// Nodes that did not make the schedule carry no bindings or dependencies.
        void clear_unscheduled_nodes() {
            for (PlannedNode &p : snap_->nodes_) {
                if (p.order == ~0u) {
                    p.bindings.clear();
                    p.dependencies.clear();
                }
            }
        }

        // ---- queue assignment -----------------------------------------------------------------------------------------------------

        /// The queue a node runs on: its hint where the backend has that queue, async compute also being chosen automatically for
        /// compute work that shares a level with graphics work.
        [[nodiscard]] RHI::QueueClass choose_queue(const PlannedNode &p, const std::vector<u32> &graphics_in_level) const {
            const Capabilities &caps = options_.capabilities;
            switch (p.decl.kind) {
                case NodeKind::Compute:
                    if (p.decl.queue == QueueHint::AsyncCompute && caps.async_compute) return RHI::QueueClass::Compute;
                    if (p.decl.queue == QueueHint::Any && options_.auto_async_compute && caps.async_compute && graphics_in_level[p.level] > 0) return RHI::QueueClass::Compute;
                    if (p.decl.queue == QueueHint::Transfer && caps.transfer_queue) return RHI::QueueClass::Transfer;
                    break;
                case NodeKind::Transfer:
                    if ((p.decl.queue == QueueHint::Transfer || p.decl.queue == QueueHint::Any) && caps.transfer_queue) return RHI::QueueClass::Transfer;
                    break;
                default: break;
            }
            return RHI::QueueClass::Graphics;
        }

        void assign_queues() {
            std::vector<u32> graphics_in_level(snap_->levels_.size(), 0);
            for (const u32 n : snap_->order_) {
                const PlannedNode &p = snap_->nodes_[n];
                if (is_gpu_graphics_kind(p.decl.kind)) ++graphics_in_level[p.level];
            }
            for (const u32 n : snap_->order_) {
                PlannedNode &p = snap_->nodes_[n];
                p.uses_queue = p.decl.kind != NodeKind::Cpu;
                p.queue = p.uses_queue ? choose_queue(p, graphics_in_level) : RHI::QueueClass::Graphics;
                p.async_queue = p.queue != RHI::QueueClass::Graphics;
                if (p.async_queue) ++snap_->stats_.async_nodes;
            }
            snap_->batches_.assign(3, {});
            for (const u32 n : snap_->order_) {
                const PlannedNode &p = snap_->nodes_[n];
                if (p.uses_queue) snap_->batches_[static_cast<usize>(p.queue) < 3 ? static_cast<usize>(p.queue) : 0].push_back(n);
            }
        }

        // ---- resources actually used, and their lifetimes -------------------------------------------------------------------------

        /// Keeps only the resources scheduled nodes touch, renumbering them in first-use order.
        void compact_resources() {
            std::vector<u32> remap(resources_.size(), ~0u);
            std::vector<PlannedResource> kept;
            for (const u32 n : snap_->order_) {
                for (PlannedBinding &b : snap_->nodes_[n].bindings) {
                    if (b.resource == ~0u) continue;
                    if (remap[b.resource] == ~0u) {
                        remap[b.resource] = static_cast<u32>(kept.size());
                        PlannedResource r = std::move(resources_[b.resource]);
                        r.index = remap[b.resource];
                        kept.push_back(std::move(r));
                    }
                    b.resource = remap[b.resource];
                }
            }
            for (PlannedResource &r : kept) {
                if (r.producer != ~0u && snap_->nodes_[r.producer].order == ~0u) r.producer = ~0u;
            }
            snap_->resources_ = std::move(kept);
            compute_lifetimes();
        }

        void compute_lifetimes() {
            for (const u32 n : snap_->order_) {
                const i32 pos = static_cast<i32>(snap_->nodes_[n].order);
                for (const PlannedBinding &b : snap_->nodes_[n].bindings) {
                    if (b.resource == ~0u) continue;
                    PlannedResource &r = snap_->resources_[b.resource];
                    if (r.first_use < 0 || pos < r.first_use) r.first_use = pos;
                    r.last_use = std::max(r.last_use, pos);
                    if (std::ranges::find(r.users, n) == r.users.end()) r.users.push_back(n);
                }
            }
        }

        // ---- aliasing -------------------------------------------------------------------------------------------------------------

        /// A set of transient resources that can share memory because their lifetimes are ordered.
        struct AliasCandidateGroup {
            ResourceDesc desc;
            std::vector<u32> res;
            i32 end = -1;
            std::vector<u32> last_users;
        };

        /// Resources that may alias, ordered by first use.
        [[nodiscard]] std::vector<u32> alias_candidates() const {
            std::vector<u32> candidates;
            for (const PlannedResource &r : snap_->resources_) {
                if (r.desc.alias == AliasPolicy::Allowed && r.desc.lifetime == Lifetime::Transient && !r.exported && r.desc.history_depth == 0 &&
                    r.desc.kind != ResourceKind::Value && r.producer != ~0u && r.first_use >= 0) {
                    candidates.push_back(r.index);
                }
            }
            std::ranges::sort(candidates, [&](u32 a, u32 b) {
                const PlannedResource &ra = snap_->resources_[a], &rb = snap_->resources_[b];
                return ra.first_use != rb.first_use ? ra.first_use < rb.first_use : a < b;
            });
            return candidates;
        }

        /// `reach[pos]` has bit `s` set when the node at schedule position `s` transitively depends on the one at `pos`.
        [[nodiscard]] std::vector<Bits> compute_reachability() const {
            const u32 count = static_cast<u32>(snap_->order_.size());
            std::vector<Bits> reach(count, Bits(count));
            std::vector<std::vector<u32>> succ(count);
            for (const u32 n : snap_->order_) {
                for (const u32 d : snap_->nodes_[n].dependencies) {
                    if (snap_->nodes_[d].order != ~0u) succ[snap_->nodes_[d].order].push_back(snap_->nodes_[n].order);
                }
            }
            for (u32 pos = count; pos-- > 0;) {
                for (const u32 s : succ[pos]) {
                    reach[pos].set(s);
                    reach[pos].merge(reach[s]);
                }
            }
            return reach;
        }

        [[nodiscard]] std::vector<u32> user_positions(const PlannedResource &r) const {
            std::vector<u32> positions;
            for (const u32 user : r.users) positions.push_back(snap_->nodes_[user].order);
            return positions;
        }

        /// Whether `r` can join `g`: `g` is done before `r` starts, they are compatible, and every last user of `g` runs before `r`'s producer.
        [[nodiscard]] bool can_join(const AliasCandidateGroup &g, const PlannedResource &r, const std::vector<Bits> &reach) const {
            if (g.end >= r.first_use || !g.desc.alias_compatible(r.desc)) return false;
            const u32 producer_pos = snap_->nodes_[r.producer].order;
            return std::ranges::all_of(g.last_users, [&](u32 pos) { return reach[pos].test(producer_pos); });
        }

        void alias_resources() {
            const std::vector<u32> candidates = alias_candidates();
            const bool can_alias = options_.alias_resources && snap_->order_.size() <= 20000 && candidates.size() > 1;
            std::vector<Bits> reach;
            if (can_alias) reach = compute_reachability();

            u64 without = 0, with = 0;
            std::vector<AliasCandidateGroup> groups;
            for (const u32 ri : candidates) {
                const PlannedResource &r = snap_->resources_[ri];
                without += r.desc.estimated_bytes();
                AliasCandidateGroup *target = nullptr;
                if (can_alias) {
                    for (AliasCandidateGroup &g : groups) {
                        if (can_join(g, r, reach)) {
                            target = &g;
                            break;
                        }
                    }
                }
                if (target == nullptr) {
                    groups.push_back(AliasCandidateGroup{.desc = r.desc});
                    target = &groups.back();
                }
                target->res.push_back(ri);
                target->end = r.last_use;
                target->last_users = user_positions(r);
            }
            for (const AliasCandidateGroup &g : groups) {
                with += g.desc.estimated_bytes();
                if (g.res.size() < 2) continue;
                AliasGroup out;
                out.index = static_cast<u32>(snap_->alias_groups_.size());
                out.desc = g.desc;
                out.resources = g.res;
                out.bytes = g.desc.estimated_bytes();
                for (const u32 ri : g.res) snap_->resources_[ri].alias_group = out.index;
                snap_->alias_groups_.push_back(std::move(out));
            }
            snap_->stats_.bytes_without_aliasing = without;
            snap_->stats_.bytes_with_aliasing = with;
        }

        // ---- barriers -------------------------------------------------------------------------------------------------------------

        /// What has happened to one resource so far, in schedule order.
        struct AccessHistory {
            u32 writer = ~0u;
            AccessKind writer_access = AccessKind::Token;
            std::vector<std::pair<u32, AccessKind>> readers;
            u32 current_class = 0;
            u32 current_node = ~0u;
            AccessKind current_access = AccessKind::Token;
        };

        void emit_barrier(u32 resource, u32 src, u32 dst, AccessKind sa, AccessKind da, Hazard h) {
            if (src == dst) return;
            if (!emitted_barriers_.emplace(resource, src, dst, static_cast<u8>(sa), static_cast<u8>(da)).second) return;
            PlannedBarrier b;
            b.resource = resource;
            b.src_node = src;
            b.dst_node = dst;
            b.src_access = sa;
            b.dst_access = da;
            b.hazard = h;
            const PlannedNode &s = snap_->nodes_[src];
            const PlannedNode &d = snap_->nodes_[dst];
            b.cross_queue = s.uses_queue && d.uses_queue && s.queue != d.queue;
            snap_->barriers_.push_back(b);
        }

        void barriers_for_read(u32 n, const PlannedBinding &b, AccessHistory &h) {
            if (h.writer != ~0u && h.writer != n) {
                emit_barrier(b.resource, h.writer, n, h.writer_access, b.access, Hazard::ReadAfterWrite);
            } else if (h.current_node != ~0u && h.current_node != n && h.current_class != 0 && access_layout_class(b.access) != 0 && access_layout_class(b.access) != h.current_class) {
                emit_barrier(b.resource, h.current_node, n, h.current_access, b.access, Hazard::LayoutChange);
            }
            h.readers.emplace_back(n, b.access);
        }

        void barriers_for_write(u32 n, const PlannedBinding &b, AccessHistory &h) {
            const bool reads_too = b.access == AccessKind::StorageReadWrite || b.direction == PinDirection::Input;
            if (reads_too && h.writer != ~0u && h.writer != n && h.readers.empty()) emit_barrier(b.resource, h.writer, n, h.writer_access, b.access, Hazard::ReadAfterWrite);
            for (const auto &[reader, access] : h.readers) emit_barrier(b.resource, reader, n, access, b.access, Hazard::WriteAfterRead);
            if (h.readers.empty() && h.writer != ~0u && h.writer != n && !reads_too) emit_barrier(b.resource, h.writer, n, h.writer_access, b.access, Hazard::WriteAfterWrite);
            h.writer = n;
            h.writer_access = b.access;
            h.readers.clear();
        }

        void plan_barriers() {
            std::vector<AccessHistory> hist(snap_->resources_.size());
            for (const u32 n : snap_->order_) {
                for (const PlannedBinding &b : snap_->nodes_[n].bindings) {
                    if (b.resource == ~0u || b.access == AccessKind::Token || b.history_age != 0) continue;
                    AccessHistory &h = hist[b.resource];
                    if (access_writes(b.access)) barriers_for_write(n, b, h);
                    else barriers_for_read(n, b, h);
                    h.current_class = access_layout_class(b.access);
                    h.current_node = n;
                    h.current_access = b.access;
                }
            }
            snap_->stats_.barriers = static_cast<u32>(snap_->barriers_.size());
        }

        // ---- cross-queue syncs (timeline semaphore points, reduced) ---------------------------------------------------------------

        struct SyncCandidate {
            u32 signal, wait;
        };

        /// For each node, the latest signalling node per other queue it depends on, skipping signals an earlier node of the same queue
        /// already waited on.
        [[nodiscard]] std::vector<SyncCandidate> reduce_syncs() const {
            // covered[wait_queue][signal_queue] = highest signal position already waited on by an earlier node of the waiting queue.
            i64 covered[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}};
            std::vector<SyncCandidate> kept;
            for (const u32 n : snap_->order_) {
                const PlannedNode &w = snap_->nodes_[n];
                if (!w.uses_queue) continue;
                i64 best[3] = {-1, -1, -1};
                u32 best_node[3] = {~0u, ~0u, ~0u};
                for (const u32 d : w.dependencies) {
                    const PlannedNode &s = snap_->nodes_[d];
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
                    kept.push_back(SyncCandidate{best_node[sq], n});
                }
            }
            return kept;
        }

        /// Timeline values: the rank of the signalling node among the signals of its queue, in queue order.
        [[nodiscard]] std::map<u32, u64> timeline_values(const std::vector<SyncCandidate> &kept) const {
            std::map<u32, u64> value_of;
            for (usize q = 0; q < 3; ++q) {
                std::set<u32> signalers;
                for (const SyncCandidate &c : kept) {
                    if (static_cast<usize>(snap_->nodes_[c.signal].queue) == q) signalers.insert(snap_->nodes_[c.signal].order);
                }
                u64 value = 0;
                for (const u32 pos : signalers) value_of[snap_->order_[pos]] = ++value;
            }
            return value_of;
        }

        void plan_queue_syncs() {
            const std::vector<SyncCandidate> kept = reduce_syncs();
            std::map<u32, u64> value_of = timeline_values(kept);
            for (const SyncCandidate &c : kept) {
                const PlannedNode &s = snap_->nodes_[c.signal];
                const PlannedNode &w = snap_->nodes_[c.wait];
                snap_->syncs_.push_back(QueueSync{c.signal, c.wait, s.queue, w.queue, value_of[c.signal]});
            }
            snap_->stats_.queue_syncs = static_cast<u32>(snap_->syncs_.size());
        }

        // ---- finish ---------------------------------------------------------------------------------------------------------------

        /// A hash of everything the executor will act on, so two plans can be compared cheaply.
        [[nodiscard]] u64 hash_plan() const {
            u64 plan = hash_combine(snap_->order_.size(), snap_->resources_.size());
            for (const u32 n : snap_->order_) {
                const PlannedNode &p = snap_->nodes_[n];
                plan = hash_combine(plan, hash_string(p.path));
                plan = hash_combine(plan, p.level);
                plan = hash_combine(plan, static_cast<u64>(p.queue) + (p.uses_queue ? 10 : 0));
                for (const PlannedBinding &b : p.bindings) plan = hash_combine(plan, hash_combine(b.resource, hash_combine(b.version, static_cast<u64>(b.access))));
            }
            for (const PlannedResource &r : snap_->resources_) plan = hash_combine(plan, hash_combine(r.desc.hash(), r.alias_group));
            for (const PlannedBarrier &b : snap_->barriers_) plan = hash_combine(plan, hash_combine(b.resource, hash_combine(b.src_node, b.dst_node)));
            for (const QueueSync &s : snap_->syncs_) plan = hash_combine(plan, hash_combine(s.signal_node, hash_combine(s.wait_node, s.value)));
            return plan;
        }

        void finish() {
            for (const Diagnostic &d : propagation_) snap_->diagnostics_.push_back(d);
            for (u32 n = 0; n < node_count_; ++n) {
                for (const Diagnostic &d : node_diags_[n]) snap_->diagnostics_.push_back(d);
            }
            snap_->stats_.nodes = node_count_;
            snap_->stats_.scheduled = static_cast<u32>(snap_->order_.size());
            for (const PlannedNode &p : snap_->nodes_) {
                snap_->stats_.culled += p.state == NodeState::Culled ? 1 : 0;
                snap_->stats_.invalid += p.state == NodeState::Invalid ? 1 : 0;
            }
            snap_->stats_.levels = static_cast<u32>(snap_->levels_.size());
            snap_->stats_.alias_groups = static_cast<u32>(snap_->alias_groups_.size());
            snap_->plan_hash_ = hash_plan();
        }

        GraphView view_;
        const CompileOptions &options_;
        const std::shared_ptr<const GraphSnapshot> &previous_;

        Flat flat_;
        u32 node_count_ = 0;
        u64 caps_hash_ = 0;
        std::vector<std::vector<u32>> incoming_, outgoing_;
        std::vector<u32> topo_;
        std::vector<bool> in_topo_;
        std::vector<u64> key_;

        std::shared_ptr<GraphSnapshot> snapshot_;
        GraphSnapshot *snap_ = nullptr;
        std::vector<std::vector<Diagnostic>> node_diags_;
        std::vector<Diagnostic> propagation_;
        /// Edges that still carry data (producer valid); shrinks as nodes turn invalid.
        std::vector<bool> edge_active_;
        std::vector<bool> live_;

        std::vector<std::unordered_map<UString, OutRef>> out_map_;
        std::vector<PlannedResource> resources_;
        std::map<std::pair<u32, u32>, u32> modifiers_; // (resource, version read) -> modifying node
        std::vector<PendingTemporal> pending_temporal_;
        std::set<std::tuple<u32, u32, u32, u8, u8>> emitted_barriers_;
    };

    std::shared_ptr<const GraphSnapshot> GraphCompiler::compile(const GraphDefinition &definition, const CompileOptions &options,
                                                                const std::shared_ptr<const GraphSnapshot> &previous) {
        return Session(definition, options, previous).run();
    }

} // namespace SFT::Renderer::Graph
