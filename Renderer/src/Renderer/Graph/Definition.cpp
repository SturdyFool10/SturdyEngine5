#include <Renderer/Graph/Definition.hpp>

#include <algorithm>
#include <unordered_set>

namespace SFT::Renderer::Graph {

    namespace {

        [[nodiscard]] GraphError error(GraphError::Code code, std::string message) { return GraphError{code, std::move(message)}; }

        [[nodiscard]] ResourceKind kind_for_type(std::string_view type) noexcept {
            if (type == "texture") return ResourceKind::Texture;
            if (type == "buffer") return ResourceKind::Buffer;
            if (type == "value") return ResourceKind::Value;
            if (type == "acceleration_structure") return ResourceKind::AccelerationStructure;
            return ResourceKind::Custom;
        }

    } // namespace

    // ---- registry --------------------------------------------------------------------------------------------------------------------

    void NodeRegistry::register_type(std::shared_ptr<const NodeType> type) {
        if (!type) return;
        auto guard = types_.lock();
        (*guard)[std::string(type->name())] = std::move(type);
    }

    bool NodeRegistry::unregister_type(std::string_view name) {
        auto guard = types_.lock();
        return guard->erase(std::string(name)) != 0;
    }

    std::shared_ptr<const NodeType> NodeRegistry::find(std::string_view name) const {
        auto guard = types_.lock();
        const auto it = guard->find(std::string(name));
        return it == guard->end() ? nullptr : it->second;
    }

    std::vector<std::string> NodeRegistry::names() const {
        auto guard = types_.lock();
        std::vector<std::string> out;
        out.reserve(guard->size());
        for (const auto &[name, type] : *guard) out.push_back(name);
        std::ranges::sort(out);
        return out;
    }

    // ---- definition helpers ----------------------------------------------------------------------------------------------------------

    GraphDefinition::GraphDefinition(std::shared_ptr<NodeRegistry> registry) : registry_(std::move(registry)) {}

    GraphDefinition::NodeData *GraphDefinition::live(State &state, NodeId id) {
        if (id.index >= state.nodes.size()) return nullptr;
        NodeData &n = state.nodes[id.index];
        return n.alive && n.generation == id.generation ? &n : nullptr;
    }

    const GraphDefinition::NodeData *GraphDefinition::live(const State &state, NodeId id) {
        if (id.index >= state.nodes.size()) return nullptr;
        const NodeData &n = state.nodes[id.index];
        return n.alive && n.generation == id.generation ? &n : nullptr;
    }

    bool GraphDefinition::pin_types_compatible(const PinDecl &out, const PinDecl &in) noexcept {
        if (out.type == in.type) return true;
        return std::ranges::find(in.accepts, out.type) != in.accepts.end();
    }

    void GraphDefinition::declare_node(NodeData &node) {
        NodeDecl decl;
        if (node.subgraph) {
            decl.kind = NodeKind::Cpu;
            for (const SubgraphExposure &exposure : node.exposures) {
                const std::optional<NodeId> inner_id = node.subgraph->find_node(exposure.inner_node);
                const std::optional<NodeInfo> inner = inner_id ? node.subgraph->node(*inner_id) : std::nullopt;
                const PinDecl *inner_pin = inner ? inner->decl.find_pin(exposure.inner_pin, exposure.direction) : nullptr;
                if (inner_pin == nullptr) continue; // validated when the subgraph node is added; a changed inner graph drops the pin
                PinDecl pin = *inner_pin;
                pin.name = exposure.outer_pin;
                pin.in_place_of.clear();
                decl.pins.push_back(std::move(pin));
            }
        } else if (node.type) {
            node.type->describe(decl, *node.config);
        }
        for (PinDecl &pin : decl.pins) {
            if (pin.direction == PinDirection::Output) {
                pin.resource.type = pin.type;
                pin.resource.kind = kind_for_type(pin.type);
                if (pin.resource.label.empty()) pin.resource.label = node.name + "." + pin.name;
            }
        }
        node.decl = std::move(decl);
    }

    NodeInfo GraphDefinition::make_info(const State &state, u32 index) {
        const NodeData &n = state.nodes[index];
        NodeInfo info;
        info.id = NodeId{index, n.generation};
        info.type = n.type_name;
        info.name = n.name;
        info.config = n.config;
        info.node_type = n.type;
        info.decl = n.decl;
        info.revision = n.revision;
        info.metadata = n.metadata;
        info.one_shot = n.one_shot;
        info.root = n.root;
        info.subgraph = n.subgraph;
        info.exposures = n.exposures;
        return info;
    }

    void GraphDefinition::remove_edge_locked(State &state, u32 index) {
        EdgeData &e = state.edges[index];
        e.alive = false;
        ++e.generation;
        e.from_pin.clear();
        e.to_pin.clear();
        state.free_edges.push_back(index);
    }

    RedeclareResult GraphDefinition::redeclare_locked(State &state, u32 node_index) {
        RedeclareResult result;
        NodeData &node = state.nodes[node_index];
        declare_node(node);
        ++node.revision;
        ++state.revision;
        for (u32 ei = 0; ei < state.edges.size(); ++ei) {
            EdgeData &e = state.edges[ei];
            if (!e.alive || (e.from.index != node_index && e.to.index != node_index)) continue;
            const NodeData *from = live(state, e.from);
            const NodeData *to = live(state, e.to);
            const PinDecl *out = from != nullptr ? from->decl.find_pin(e.from_pin, PinDirection::Output) : nullptr;
            const PinDecl *in = to != nullptr ? to->decl.find_pin(e.to_pin, PinDirection::Input) : nullptr;
            if (out != nullptr && in != nullptr && pin_types_compatible(*out, *in)) continue;
            result.dropped.push_back(EdgeInfo{EdgeId{ei, e.generation}, e.from, e.from_pin, e.to, e.to_pin, e.temporal_frames});
            remove_edge_locked(state, ei);
        }
        return result;
    }

    RedeclareResult GraphDefinition::set_config_locked(State &state, u32 node_index, PropertyBag config) {
        state.nodes[node_index].config = std::make_shared<const PropertyBag>(std::move(config));
        return redeclare_locked(state, node_index);
    }

    RedeclareResult GraphDefinition::remove_node_locked(State &state, NodeId id) {
        RedeclareResult result;
        for (u32 ei = 0; ei < state.edges.size(); ++ei) {
            EdgeData &e = state.edges[ei];
            if (!e.alive || (e.from != id && e.to != id)) continue;
            result.dropped.push_back(EdgeInfo{EdgeId{ei, e.generation}, e.from, e.from_pin, e.to, e.to_pin, e.temporal_frames});
            remove_edge_locked(state, ei);
        }
        NodeData &n = state.nodes[id.index];
        n = NodeData{.generation = n.generation + 1, .alive = false};
        state.free_nodes.push_back(id.index);
        ++state.revision;
        return result;
    }

    std::expected<NodeId, GraphError> GraphDefinition::add_node_locked(State &state, const NodeRegistry &registry, std::string_view type, std::string name, PropertyBag config) {
        std::shared_ptr<const NodeType> node_type = registry.find(type);
        if (!node_type) return std::unexpected(error(GraphError::Code::UnknownNodeType, "no node type named '" + std::string(type) + "' is registered"));
        if (name.empty()) name = std::string(type);
        for (const NodeData &n : state.nodes) {
            if (n.alive && n.name == name) return std::unexpected(error(GraphError::Code::DuplicateName, "a node named '" + name + "' already exists"));
        }
        u32 index;
        if (!state.free_nodes.empty()) {
            index = state.free_nodes.back();
            state.free_nodes.pop_back();
        } else {
            index = static_cast<u32>(state.nodes.size());
            state.nodes.emplace_back();
        }
        NodeData &n = state.nodes[index];
        const u32 generation = n.generation;
        n = NodeData{};
        n.generation = generation;
        n.alive = true;
        n.type_name = std::string(type);
        n.name = std::move(name);
        n.config = std::make_shared<const PropertyBag>(std::move(config));
        n.type = std::move(node_type);
        n.revision = 1;
        declare_node(n);
        ++state.revision;
        return NodeId{index, generation};
    }

    std::expected<EdgeId, GraphError> GraphDefinition::connect_locked(State &state, NodeId from, std::string_view from_pin, NodeId to, std::string_view to_pin, ConnectOptions options) {
        const NodeData *fn = live(state, from);
        const NodeData *tn = live(state, to);
        if (fn == nullptr || tn == nullptr) return std::unexpected(error(GraphError::Code::UnknownNode, "connect: a node does not exist (removed?)"));
        if (from == to && options.temporal_frames == 0) return std::unexpected(error(GraphError::Code::InvalidArgument, "a node cannot feed itself within one execution; use a temporal edge"));
        const PinDecl *out = fn->decl.find_pin(from_pin, PinDirection::Output);
        if (out == nullptr) {
            const bool wrong_way = fn->decl.find_pin(from_pin, PinDirection::Input) != nullptr;
            return std::unexpected(error(wrong_way ? GraphError::Code::DirectionMismatch : GraphError::Code::UnknownPin,
                                         "'" + fn->name + "' has no output pin '" + std::string(from_pin) + "'"));
        }
        const PinDecl *in = tn->decl.find_pin(to_pin, PinDirection::Input);
        if (in == nullptr) {
            const bool wrong_way = tn->decl.find_pin(to_pin, PinDirection::Output) != nullptr;
            return std::unexpected(error(wrong_way ? GraphError::Code::DirectionMismatch : GraphError::Code::UnknownPin,
                                         "'" + tn->name + "' has no input pin '" + std::string(to_pin) + "'"));
        }
        if (!pin_types_compatible(*out, *in)) {
            return std::unexpected(error(GraphError::Code::TypeMismatch, "cannot connect " + fn->name + "." + std::string(from_pin) + " (" + out->type + ") to " + tn->name + "." +
                                                                             std::string(to_pin) + " (" + in->type + ")"));
        }
        if (!in->multi) {
            for (const EdgeData &e : state.edges) {
                if (e.alive && e.to == to && e.to_pin == to_pin) {
                    return std::unexpected(error(GraphError::Code::InputAlreadyConnected, "input " + tn->name + "." + std::string(to_pin) + " is already connected"));
                }
            }
        }
        u32 index;
        if (!state.free_edges.empty()) {
            index = state.free_edges.back();
            state.free_edges.pop_back();
        } else {
            index = static_cast<u32>(state.edges.size());
            state.edges.emplace_back();
        }
        EdgeData &e = state.edges[index];
        e.alive = true;
        e.from = from;
        e.from_pin = std::string(from_pin);
        e.to = to;
        e.to_pin = std::string(to_pin);
        e.temporal_frames = options.temporal_frames;
        ++state.revision;
        // A producer feeding a temporal edge must keep that many past copies; the compiler reads it from the edge, the revision tells it to look.
        return EdgeId{index, e.generation};
    }

    // ---- definition API --------------------------------------------------------------------------------------------------------------

    std::expected<NodeId, GraphError> GraphDefinition::add_node(std::string_view type, std::string name, PropertyBag config) {
        auto guard = state_.lock();
        return add_node_locked(*guard, *registry_, type, std::move(name), std::move(config));
    }

    std::expected<NodeId, GraphError> GraphDefinition::add_subgraph(std::string name, std::shared_ptr<const GraphDefinition> inner, std::vector<SubgraphExposure> exposures) {
        if (!inner || inner.get() == this) return std::unexpected(error(GraphError::Code::InvalidArgument, "a subgraph needs a different, non-null inner graph"));
        for (const SubgraphExposure &exposure : exposures) {
            const std::optional<NodeId> id = inner->find_node(exposure.inner_node);
            const std::optional<NodeInfo> info = id ? inner->node(*id) : std::nullopt;
            if (!info) return std::unexpected(error(GraphError::Code::UnknownNode, "subgraph exposure names missing inner node '" + exposure.inner_node + "'"));
            if (info->decl.find_pin(exposure.inner_pin, exposure.direction) == nullptr) {
                return std::unexpected(error(GraphError::Code::UnknownPin, "subgraph exposure names missing pin '" + exposure.inner_node + "." + exposure.inner_pin + "'"));
            }
        }
        auto guard = state_.lock();
        State &state = *guard;
        if (name.empty()) name = "subgraph";
        for (const NodeData &n : state.nodes) {
            if (n.alive && n.name == name) return std::unexpected(error(GraphError::Code::DuplicateName, "a node named '" + name + "' already exists"));
        }
        u32 index;
        if (!state.free_nodes.empty()) {
            index = state.free_nodes.back();
            state.free_nodes.pop_back();
        } else {
            index = static_cast<u32>(state.nodes.size());
            state.nodes.emplace_back();
        }
        NodeData &n = state.nodes[index];
        const u32 generation = n.generation;
        n = NodeData{};
        n.generation = generation;
        n.alive = true;
        n.type_name = "subgraph";
        n.name = std::move(name);
        n.config = std::make_shared<const PropertyBag>();
        n.revision = 1;
        n.subgraph = std::move(inner);
        n.exposures = std::move(exposures);
        declare_node(n);
        ++state.revision;
        return NodeId{index, generation};
    }

    std::expected<RedeclareResult, GraphError> GraphDefinition::remove_node(NodeId node) {
        auto guard = state_.lock();
        if (live(*guard, node) == nullptr) return std::unexpected(error(GraphError::Code::UnknownNode, "remove_node: no such node"));
        return remove_node_locked(*guard, node);
    }

    std::expected<RedeclareResult, GraphError> GraphDefinition::set_config(NodeId node, PropertyBag config) {
        auto guard = state_.lock();
        if (live(*guard, node) == nullptr) return std::unexpected(error(GraphError::Code::UnknownNode, "set_config: no such node"));
        return set_config_locked(*guard, node.index, std::move(config));
    }

    std::expected<RedeclareResult, GraphError> GraphDefinition::set_property(NodeId node, std::string key, PropertyValue value) {
        auto guard = state_.lock();
        NodeData *n = live(*guard, node);
        if (n == nullptr) return std::unexpected(error(GraphError::Code::UnknownNode, "set_property: no such node"));
        PropertyBag config = *n->config;
        config.set(std::move(key), std::move(value));
        return set_config_locked(*guard, node.index, std::move(config));
    }

    std::expected<RedeclareResult, GraphError> GraphDefinition::change_node_type(NodeId node, std::string_view type) {
        std::shared_ptr<const NodeType> replacement = registry_->find(type);
        if (!replacement) return std::unexpected(error(GraphError::Code::UnknownNodeType, "no node type named '" + std::string(type) + "' is registered"));
        auto guard = state_.lock();
        NodeData *n = live(*guard, node);
        if (n == nullptr) return std::unexpected(error(GraphError::Code::UnknownNode, "change_node_type: no such node"));
        n->type = std::move(replacement);
        n->type_name = std::string(type);
        n->subgraph.reset();
        n->exposures.clear();
        return redeclare_locked(*guard, node.index);
    }

    std::vector<NodeId> GraphDefinition::refresh_node_types() {
        std::vector<NodeId> changed;
        auto guard = state_.lock();
        State &state = *guard;
        for (u32 i = 0; i < state.nodes.size(); ++i) {
            NodeData &n = state.nodes[i];
            if (!n.alive || n.subgraph) continue;
            std::shared_ptr<const NodeType> current = registry_->find(n.type_name);
            if (!current || current == n.type) continue;
            n.type = std::move(current);
            (void)redeclare_locked(state, i);
            changed.push_back(NodeId{i, n.generation});
        }
        return changed;
    }

    void GraphDefinition::set_root(NodeId node, bool root) {
        auto guard = state_.lock();
        if (NodeData *n = live(*guard, node); n != nullptr && n->root != root) {
            n->root = root;
            ++n->revision;
            ++guard->revision;
        }
    }

    void GraphDefinition::set_one_shot(NodeId node, bool one_shot) {
        auto guard = state_.lock();
        if (NodeData *n = live(*guard, node); n != nullptr && n->one_shot != one_shot) {
            n->one_shot = one_shot;
            ++guard->revision;
        }
    }

    void GraphDefinition::set_metadata(NodeId node, std::string key, std::string value) {
        auto guard = state_.lock();
        if (NodeData *n = live(*guard, node); n != nullptr) {
            n->metadata[std::move(key)] = std::move(value);
            ++guard->revision;
        }
    }

    void GraphDefinition::touch(NodeId node) {
        auto guard = state_.lock();
        if (NodeData *n = live(*guard, node); n != nullptr) {
            ++n->revision;
            ++guard->revision;
        }
    }

    std::expected<EdgeId, GraphError> GraphDefinition::connect(NodeId from, std::string_view from_pin, NodeId to, std::string_view to_pin, ConnectOptions options) {
        auto guard = state_.lock();
        return connect_locked(*guard, from, from_pin, to, to_pin, options);
    }

    std::expected<void, GraphError> GraphDefinition::disconnect(EdgeId edge) {
        auto guard = state_.lock();
        State &state = *guard;
        if (edge.index >= state.edges.size() || !state.edges[edge.index].alive || state.edges[edge.index].generation != edge.generation) {
            return std::unexpected(error(GraphError::Code::UnknownEdge, "disconnect: no such connection"));
        }
        remove_edge_locked(state, edge.index);
        ++state.revision;
        return {};
    }

    std::expected<EdgeId, GraphError> GraphDefinition::reconnect(NodeId from, std::string_view from_pin, NodeId to, std::string_view to_pin, ConnectOptions options) {
        auto guard = state_.lock();
        State &state = *guard;
        // Remember what fed the input so a rejected new link leaves the old one in place.
        std::optional<EdgeData> previous;
        u32 previous_index = ~0u;
        for (u32 i = 0; i < state.edges.size(); ++i) {
            const EdgeData &e = state.edges[i];
            if (e.alive && e.to == to && e.to_pin == to_pin) {
                previous = e;
                previous_index = i;
                break;
            }
        }
        if (previous) remove_edge_locked(state, previous_index);
        auto made = connect_locked(state, from, from_pin, to, to_pin, options);
        if (!made && previous) {
            (void)connect_locked(state, previous->from, previous->from_pin, previous->to, previous->to_pin, ConnectOptions{previous->temporal_frames});
        }
        return made;
    }

    bool GraphDefinition::would_cycle(NodeId from, NodeId to) const {
        if (from == to) return true;
        auto guard = state_.lock();
        const State &state = *guard;
        std::vector<NodeId> stack{to};
        std::unordered_set<u32> seen{to.index};
        while (!stack.empty()) {
            const NodeId current = stack.back();
            stack.pop_back();
            for (const EdgeData &e : state.edges) {
                if (!e.alive || e.temporal_frames != 0 || e.from != current) continue;
                if (e.to == from) return true;
                if (seen.insert(e.to.index).second) stack.push_back(e.to);
            }
        }
        return false;
    }

    std::optional<NodeInfo> GraphDefinition::node(NodeId id) const {
        auto guard = state_.lock();
        if (live(*guard, id) == nullptr) return std::nullopt;
        return make_info(*guard, id.index);
    }

    std::optional<NodeId> GraphDefinition::find_node(std::string_view name) const {
        auto guard = state_.lock();
        for (u32 i = 0; i < guard->nodes.size(); ++i) {
            const NodeData &n = guard->nodes[i];
            if (n.alive && n.name == name) return NodeId{i, n.generation};
        }
        return std::nullopt;
    }

    std::vector<NodeInfo> GraphDefinition::nodes() const {
        auto guard = state_.lock();
        std::vector<NodeInfo> out;
        for (u32 i = 0; i < guard->nodes.size(); ++i) {
            if (guard->nodes[i].alive) out.push_back(make_info(*guard, i));
        }
        return out;
    }

    std::vector<EdgeInfo> GraphDefinition::edges() const {
        auto guard = state_.lock();
        std::vector<EdgeInfo> out;
        for (u32 i = 0; i < guard->edges.size(); ++i) {
            const EdgeData &e = guard->edges[i];
            if (e.alive) out.push_back(EdgeInfo{EdgeId{i, e.generation}, e.from, e.from_pin, e.to, e.to_pin, e.temporal_frames});
        }
        return out;
    }

    std::vector<EdgeInfo> GraphDefinition::edges_of(NodeId node) const {
        std::vector<EdgeInfo> out;
        for (EdgeInfo &e : edges()) {
            if (e.from == node || e.to == node) out.push_back(std::move(e));
        }
        return out;
    }

    GraphView GraphDefinition::view() const {
        auto guard = state_.lock();
        GraphView v;
        for (u32 i = 0; i < guard->nodes.size(); ++i) {
            if (guard->nodes[i].alive) v.nodes.push_back(make_info(*guard, i));
        }
        for (u32 i = 0; i < guard->edges.size(); ++i) {
            const EdgeData &e = guard->edges[i];
            if (e.alive) v.edges.push_back(EdgeInfo{EdgeId{i, e.generation}, e.from, e.from_pin, e.to, e.to_pin, e.temporal_frames});
        }
        v.revision = guard->revision;
        return v;
    }

    u64 GraphDefinition::revision() const {
        auto guard = state_.lock();
        return guard->revision;
    }

    usize GraphDefinition::node_count() const {
        auto guard = state_.lock();
        usize count = 0;
        for (const NodeData &n : guard->nodes) count += n.alive ? 1 : 0;
        return count;
    }

    std::shared_ptr<GraphDefinition> GraphDefinition::clone() const {
        auto copy = std::make_shared<GraphDefinition>(registry_);
        const GraphView v = view();
        auto guard = copy->state_.lock();
        State &state = *guard;
        std::unordered_map<u32, NodeId> mapped;
        for (const NodeInfo &info : v.nodes) {
            const u32 index = static_cast<u32>(state.nodes.size());
            NodeData &n = state.nodes.emplace_back();
            n.alive = true;
            n.type_name = info.type;
            n.name = info.name;
            n.config = info.config;
            n.type = info.node_type;
            n.decl = info.decl;
            n.revision = info.revision;
            n.metadata = info.metadata;
            n.one_shot = info.one_shot;
            n.root = info.root;
            n.subgraph = info.subgraph;
            n.exposures = info.exposures;
            mapped[info.id.index] = NodeId{index, 0};
        }
        for (const EdgeInfo &e : v.edges) {
            EdgeData &ed = state.edges.emplace_back();
            ed.alive = true;
            ed.from = mapped[e.from.index];
            ed.from_pin = e.from_pin;
            ed.to = mapped[e.to.index];
            ed.to_pin = e.to_pin;
            ed.temporal_frames = e.temporal_frames;
        }
        return copy;
    }

    usize GraphDefinition::remove_one_shot(std::span<const NodeId> nodes) {
        auto guard = state_.lock();
        usize removed = 0;
        for (const NodeId id : nodes) {
            const NodeData *n = live(*guard, id);
            if (n != nullptr && n->one_shot) {
                (void)remove_node_locked(*guard, id);
                ++removed;
            }
        }
        return removed;
    }

    // ---- recorder --------------------------------------------------------------------------------------------------------------------

    NodeRef GraphRecorder::add_node(std::string type, std::string name, PropertyBag config) {
        operations_.emplace_back(AddNode{std::move(type), std::move(name), std::move(config)});
        return NodeRef::pending(added_++);
    }
    void GraphRecorder::remove_node(NodeRef node) { operations_.emplace_back(RemoveNode{node}); }
    void GraphRecorder::connect(NodeRef from, std::string from_pin, NodeRef to, std::string to_pin, ConnectOptions options) {
        operations_.emplace_back(Connect{from, std::move(from_pin), to, std::move(to_pin), options});
    }
    void GraphRecorder::set_property(NodeRef node, std::string key, PropertyValue value) { operations_.emplace_back(SetProperty{node, std::move(key), std::move(value)}); }
    void GraphRecorder::set_root(NodeRef node, bool root) { operations_.emplace_back(SetRoot{node, root}); }
    void GraphRecorder::set_one_shot(NodeRef node, bool one_shot) { operations_.emplace_back(SetOneShot{node, one_shot}); }
    void GraphRecorder::set_metadata(NodeRef node, std::string key, std::string value) { operations_.emplace_back(SetMetadata{node, std::move(key), std::move(value)}); }

    CommitResult GraphRecorder::commit() {
        CommitResult result;
        auto guard = definition_->state_.lock();
        GraphDefinition::State &state = *guard;
        std::vector<NodeId> mapped;
        const auto resolve = [&](const NodeRef &ref) -> NodeId {
            if (ref.local == ~0u) return ref.existing;
            return ref.local < mapped.size() ? mapped[ref.local] : NodeId{};
        };
        const auto note = [&](GraphError::Code code, std::string message) { result.errors.push_back(GraphError{code, std::move(message)}); };
        for (Operation &operation : operations_) {
            std::visit(
                [&](auto &op) {
                    using T = std::decay_t<decltype(op)>;
                    if constexpr (std::is_same_v<T, AddNode>) {
                        auto made = GraphDefinition::add_node_locked(state, *definition_->registry_, op.type, std::move(op.name), std::move(op.config));
                        if (made) {
                            mapped.push_back(*made);
                            result.added.push_back(*made);
                        } else {
                            mapped.push_back(NodeId{});
                            result.added.push_back(NodeId{});
                            result.errors.push_back(made.error());
                        }
                    } else if constexpr (std::is_same_v<T, RemoveNode>) {
                        const NodeId id = resolve(op.node);
                        if (GraphDefinition::live(state, id) == nullptr) note(GraphError::Code::UnknownNode, "recorded remove_node: node is gone");
                        else (void)GraphDefinition::remove_node_locked(state, id);
                    } else if constexpr (std::is_same_v<T, Connect>) {
                        auto made = GraphDefinition::connect_locked(state, resolve(op.from), op.from_pin, resolve(op.to), op.to_pin, op.options);
                        if (!made) result.errors.push_back(made.error());
                    } else if constexpr (std::is_same_v<T, SetProperty>) {
                        const NodeId id = resolve(op.node);
                        GraphDefinition::NodeData *n = GraphDefinition::live(state, id);
                        if (n == nullptr) {
                            note(GraphError::Code::UnknownNode, "recorded set_property: node is gone");
                        } else {
                            PropertyBag config = *n->config;
                            config.set(std::move(op.key), std::move(op.value));
                            (void)GraphDefinition::set_config_locked(state, id.index, std::move(config));
                        }
                    } else if constexpr (std::is_same_v<T, SetRoot>) {
                        if (GraphDefinition::NodeData *n = GraphDefinition::live(state, resolve(op.node)); n != nullptr) {
                            n->root = op.value;
                            ++n->revision;
                            ++state.revision;
                        } else note(GraphError::Code::UnknownNode, "recorded set_root: node is gone");
                    } else if constexpr (std::is_same_v<T, SetOneShot>) {
                        if (GraphDefinition::NodeData *n = GraphDefinition::live(state, resolve(op.node)); n != nullptr) {
                            n->one_shot = op.value;
                            ++state.revision;
                        } else note(GraphError::Code::UnknownNode, "recorded set_one_shot: node is gone");
                    } else if constexpr (std::is_same_v<T, SetMetadata>) {
                        if (GraphDefinition::NodeData *n = GraphDefinition::live(state, resolve(op.node)); n != nullptr) {
                            n->metadata[std::move(op.key)] = std::move(op.value);
                            ++state.revision;
                        } else note(GraphError::Code::UnknownNode, "recorded set_metadata: node is gone");
                    }
                },
                operation);
        }
        operations_.clear();
        added_ = 0;
        return result;
    }

} // namespace SFT::Renderer::Graph
