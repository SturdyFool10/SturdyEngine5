// Node render graph: definition editing, validation, culling, ordering, resource lifetimes, aliasing, queue assignment, sync plan, temporal edges,
// subgraphs and incremental compilation. CPU only (plans/render-graph-v2.md, stages 1-4).

#include <Renderer/Graph/Compiler.hpp>

#include <iostream>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer::Graph;

    int g_failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
    }

    ResourceDesc color(u32 w = 256, u32 h = 256, RHI::Format f = RHI::Format::RGBA16Float) {
        return ResourceDesc::texture_2d(f, w, h, RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled | RHI::TextureUsage::Storage);
    }

    PinDecl in(std::string name, AccessKind access = AccessKind::SampledRead, std::string type = "texture") {
        PinDecl p;
        p.name = std::move(name);
        p.direction = PinDirection::Input;
        p.type = std::move(type);
        p.access = access;
        return p;
    }
    PinDecl out(std::string name, ResourceDesc desc = color(), AccessKind access = AccessKind::ColorAttachmentWrite, std::string type = "texture") {
        PinDecl p;
        p.name = std::move(name);
        p.direction = PinDirection::Output;
        p.type = std::move(type);
        p.access = access;
        p.resource = std::move(desc);
        return p;
    }

    std::shared_ptr<NodeRegistry> make_registry() {
        auto registry = std::make_shared<NodeRegistry>();
        // "source": one color output. "pass": one input, one output. "sink": one input, side effect. "join": two inputs.
        registry->register_type(std::make_shared<FunctionNodeType>("source", [](NodeDecl &d, const PropertyBag &c) {
            d.kind = NodeKind::Graphics;
            d.pins.push_back(out("out", color(static_cast<u32>(c.get_int("w", 256)), static_cast<u32>(c.get_int("h", 256)))));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("pass", [](NodeDecl &d, const PropertyBag &c) {
            d.kind = NodeKind::Graphics;
            d.pins.push_back(in("in"));
            d.pins.push_back(out("out", color(static_cast<u32>(c.get_int("w", 256)), static_cast<u32>(c.get_int("h", 256)))));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("compute", [](NodeDecl &d, const PropertyBag &c) {
            d.kind = NodeKind::Compute;
            d.queue = c.get_bool("async") ? QueueHint::AsyncCompute : QueueHint::Any;
            d.queue_required = c.get_bool("require_async");
            d.pins.push_back(in("in", AccessKind::StorageRead));
            d.pins.push_back(out("out", color(), AccessKind::StorageWrite));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("sink", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Graphics;
            d.side_effect = true;
            d.pins.push_back(in("in"));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("join", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Graphics;
            d.pins.push_back(in("a"));
            d.pins.push_back(in("b"));
            d.pins.push_back(out("out"));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("optional_input", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Graphics;
            d.side_effect = true;
            d.pins.push_back(in("a"));
            PinDecl b = in("b");
            b.optional = true;
            d.pins.push_back(b);
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("buffer_source", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Compute;
            d.pins.push_back(out("buf", ResourceDesc::storage_buffer(1024), AccessKind::StorageWrite, "buffer"));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("accum", [](NodeDecl &d, const PropertyBag &) {
            // Temporal accumulation: reads its own previous output through a temporal edge.
            d.kind = NodeKind::Graphics;
            d.pins.push_back(in("current"));
            d.pins.push_back(in("history"));
            d.pins.push_back(out("out"));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("modify", [](NodeDecl &d, const PropertyBag &) {
            // Updates its input in place (storage read/write on one allocation).
            d.kind = NodeKind::Compute;
            d.pins.push_back(in("buf", AccessKind::StorageReadWrite, "buffer"));
            PinDecl o = out("buf_out", ResourceDesc::storage_buffer(1024), AccessKind::StorageReadWrite, "buffer");
            o.in_place_of = "buf";
            d.pins.push_back(o);
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("buffer_reader", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Compute;
            d.side_effect = true;
            d.pins.push_back(in("buf", AccessKind::StorageRead, "buffer"));
        }));
        registry->register_type(std::make_shared<FunctionNodeType>("needs_rt", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::RayTracing;
            d.side_effect = true;
            d.required_features = {"ray_tracing"};
        }));
        return registry;
    }

    NodeId add(GraphDefinition &g, std::string_view type, std::string name, PropertyBag config = {}) {
        auto id = g.add_node(type, std::move(name), std::move(config));
        check(id.has_value(), "add_node failed");
        return id ? *id : NodeId{};
    }

    void link(GraphDefinition &g, NodeId a, std::string_view ap, NodeId b, std::string_view bp, ConnectOptions options = {}) {
        auto e = g.connect(a, ap, b, bp, options);
        if (!e) std::cerr << "connect error: " << e.error().message << '\n';
        check(e.has_value(), "connect failed");
    }

    bool has_diag(const GraphSnapshot &s, std::string_view code) {
        for (const Diagnostic &d : s.diagnostics()) {
            if (d.code.cpp_string_view() == code) return true;
        }
        return false;
    }

    // -------------------------------------------------------------------------------------------------------------------------------

    void definition_editing() {
        GraphDefinition g(make_registry());
        const NodeId a = add(g, "source", "a");
        const NodeId b = add(g, "pass", "b");
        const NodeId s = add(g, "sink", "s");
        check(!g.add_node("source", "a").has_value(), "duplicate names are rejected");
        check(!g.add_node("nope", "x").has_value() && g.add_node("nope", "x").error().code == GraphError::Code::UnknownNodeType, "unknown node type is reported");
        link(g, a, "out", b, "in");
        link(g, b, "out", s, "in");
        check(g.node_count() == 3 && g.edges().size() == 2, "nodes and edges are counted");
        check(!g.connect(a, "out", s, "in").has_value() && g.connect(a, "out", s, "in").error().code == GraphError::Code::InputAlreadyConnected, "an input has a single driver");
        check(g.connect(a, "nope", s, "in").error().code == GraphError::Code::UnknownPin, "unknown pin is reported");
        check(g.connect(s, "in", a, "out").error().code == GraphError::Code::UnknownPin || g.connect(s, "in", a, "out").error().code == GraphError::Code::DirectionMismatch, "connecting an input as a source fails");
        check(g.connect(b, "in", b, "in").error().code != GraphError::Code::UnknownNode, "self connection with a wrong pin direction is an error");
        check(g.would_cycle(s, a) && g.would_cycle(b, a) && !g.would_cycle(a, s) && g.would_cycle(a, a), "would_cycle: a link whose target already reaches its source closes a cycle");
        const NodeId buf = add(g, "buffer_source", "buf");
        check(g.connect(buf, "buf", b, "in").error().code == GraphError::Code::TypeMismatch, "buffer into texture pin is a type mismatch");

        // Reconnect keeps the old link when the new one is invalid.
        const NodeId c = add(g, "source", "c");
        auto re = g.reconnect(c, "out", b, "in");
        check(re.has_value(), "reconnect replaces the driver");
        check(!g.reconnect(buf, "buf", b, "in").has_value() && g.edges_of(b).size() == 2, "a failed reconnect leaves the previous link");

        // Removing a node drops its edges; the id is not reused for another node.
        auto removed = g.remove_node(b);
        check(removed.has_value() && removed->dropped.size() == 2, "removing a node reports the dropped connections");
        const NodeId d = add(g, "source", "d");
        check(d.index == b.index && d.generation != b.generation && !g.node(b).has_value(), "a stale id does not resolve to the node that reused its slot");

        // Config changes redeclare pins and keep compatible links.
        GraphDefinition g2(make_registry());
        const NodeId src = add(g2, "source", "src");
        const NodeId snk = add(g2, "sink", "snk");
        link(g2, src, "out", snk, "in");
        auto changed = g2.set_property(src, "w", i64{512});
        check(changed.has_value() && changed->dropped.empty() && g2.edges().size() == 1, "a config change that keeps the pin keeps the link");
        // A type that replaces the pin set drops what no longer fits.
        g2.registry()->register_type(std::make_shared<FunctionNodeType>("source", [](NodeDecl &decl, const PropertyBag &) { decl.pins.push_back(out("renamed")); }));
        const auto refreshed = g2.refresh_node_types();
        check(refreshed.size() == 1 && g2.edges().empty(), "replacing a registered type re-declares nodes and drops links to missing pins");
    }

    void recorder_batches() {
        GraphDefinition g(make_registry());
        GraphRecorder rec = g.record();
        const NodeRef a = rec.add_node("source", "ra");
        const NodeRef b = rec.add_node("sink", "rb");
        rec.connect(a, "out", b, "in");
        rec.set_property(a, "w", i64{128});
        rec.set_metadata(b, "editor.x", "10");
        rec.connect(a, "bogus", b, "in");
        const CommitResult result = rec.commit();
        check(result.added.size() == 2 && g.node_count() == 2 && g.edges().size() == 1, "recorded operations apply in one commit");
        check(result.errors.size() == 1, "an invalid recorded operation is reported, the rest applied");
        const auto info = g.node(result.added[0]);
        check(info && info->config->get_int("w") == 128, "recorded property change is applied");
        check(rec.size() == 0, "the recorder is empty after commit");
    }

    void validation_and_cycles() {
        GraphDefinition g(make_registry());
        const NodeId a = add(g, "pass", "a");
        const NodeId b = add(g, "pass", "b");
        const NodeId s = add(g, "sink", "s");
        link(g, a, "out", b, "in");
        link(g, b, "out", a, "in");
        link(g, b, "out", s, "in");
        const auto snap = GraphCompiler::compile(g);
        check(has_diag(*snap, "cycle"), "a dependency cycle is reported");
        check(snap->stats().scheduled == 0 && snap->stats().invalid == 3, "the cycle and its dependents are not scheduled");

        // An unrelated chain still compiles and runs while another part is broken.
        const NodeId x = add(g, "source", "x");
        const NodeId y = add(g, "sink", "y");
        link(g, x, "out", y, "in");
        const auto snap2 = GraphCompiler::compile(g);
        check(snap2->stats().scheduled == 2 && snap2->find("x")->state == NodeState::Planned && snap2->find("a")->state == NodeState::Invalid, "unrelated work still compiles beside a broken part");

        GraphDefinition h(make_registry());
        const NodeId p = add(h, "pass", "p");
        const NodeId t = add(h, "sink", "t");
        link(h, p, "out", t, "in");
        const auto snap3 = GraphCompiler::compile(h);
        check(has_diag(*snap3, "missing-input") && snap3->find("p")->state == NodeState::Invalid && snap3->find("t")->state == NodeState::Invalid, "a missing required input invalidates the node and its mandatory dependents");

        GraphDefinition o(make_registry());
        const NodeId s1 = add(o, "source", "s1");
        const NodeId opt = add(o, "optional_input", "opt");
        link(o, s1, "out", opt, "a");
        const auto snap4 = GraphCompiler::compile(o);
        check(!snap4->has_errors() && snap4->stats().scheduled == 2, "an unconnected optional input is fine");
        bool b_unconnected = false;
        for (const PlannedBinding &bind : snap4->find("opt")->bindings) b_unconnected |= bind.pin == "b" && !bind.connected;
        check(b_unconnected, "the node sees its optional input as unconnected");

        GraphDefinition feat(make_registry());
        (void)add(feat, "needs_rt", "rt");
        check(has_diag(*GraphCompiler::compile(feat), "unsupported-feature"), "a node needing an unsupported feature is invalid");
        CompileOptions with_rt;
        with_rt.capabilities.features.insert("ray_tracing");
        check(GraphCompiler::compile(feat, with_rt)->stats().scheduled == 1, "the same node schedules when the backend supports the feature");

        // No roots: everything is culled with a warning.
        GraphDefinition r(make_registry());
        (void)add(r, "source", "lonely");
        const auto snap5 = GraphCompiler::compile(r);
        check(snap5->stats().scheduled == 0 && snap5->stats().culled == 1 && has_diag(*snap5, "no-roots"), "without roots nothing is scheduled and the graph says why");
    }

    void order_levels_culling() {
        GraphDefinition g(make_registry());
        const NodeId a = add(g, "source", "a");
        const NodeId b = add(g, "source", "b");
        const NodeId j = add(g, "join", "j");
        const NodeId s = add(g, "sink", "s");
        const NodeId dead = add(g, "source", "dead");
        const NodeId dead_consumer = add(g, "pass", "dead_consumer");
        link(g, a, "out", j, "a");
        link(g, b, "out", j, "b");
        link(g, j, "out", s, "in");
        link(g, dead, "out", dead_consumer, "in");
        const auto snap = GraphCompiler::compile(g);
        check(!snap->has_errors(), "the graph compiles without errors");
        check(snap->stats().scheduled == 4 && snap->stats().culled == 2, "unreachable nodes are culled");
        check(snap->find("dead")->state == NodeState::Culled && snap->find("a")->state == NodeState::Planned, "culled nodes are marked");
        check(snap->find("a")->level == 0 && snap->find("b")->level == 0 && snap->find("j")->level == 1 && snap->find("s")->level == 2, "independent nodes share a level");
        check(snap->levels().size() == 3 && snap->levels()[0].size() == 2, "levels group independent nodes");
        check(snap->find("a")->order < snap->find("j")->order && snap->find("j")->order < snap->find("s")->order, "order respects dependencies");

        // Explicit roots: compile only the cone of one node.
        CompileOptions only;
        only.only_roots = {j};
        const auto cone = GraphCompiler::compile(g, only);
        check(cone->stats().scheduled == 3 && cone->find("s")->state == NodeState::Culled, "only_roots executes one part of the graph");

        // Resource lifetimes.
        bool lifetimes_ok = !snap->resources().empty();
        for (const PlannedResource &r : snap->resources()) lifetimes_ok &= r.first_use >= 0 && r.last_use >= r.first_use;
        check(lifetimes_ok, "every resource has a first and last use");
    }

    void aliasing() {
        // chain: s -> p1 -> p2 -> p3 -> sink; every output is the same shape, lifetimes [i, i+1] so p1.out and p3.out can share memory.
        GraphDefinition g(make_registry());
        const NodeId s = add(g, "source", "s");
        const NodeId p1 = add(g, "pass", "p1");
        const NodeId p2 = add(g, "pass", "p2");
        const NodeId p3 = add(g, "pass", "p3");
        const NodeId t = add(g, "sink", "t");
        link(g, s, "out", p1, "in");
        link(g, p1, "out", p2, "in");
        link(g, p2, "out", p3, "in");
        link(g, p3, "out", t, "in");
        const auto snap = GraphCompiler::compile(g);
        check(!snap->has_errors(), "alias chain compiles");
        check(snap->stats().alias_groups >= 1 && snap->stats().bytes_with_aliasing < snap->stats().bytes_without_aliasing, "compatible resources with ordered lifetimes share memory");
        // s.out and p2.out are alias candidates (s.out dies at p1, p2.out is born after p1), p1.out and p3.out too.
        u32 shared = 0;
        for (const AliasGroup &grp : snap->alias_groups()) shared += static_cast<u32>(grp.resources.size());
        check(shared >= 4, "two groups of two");

        CompileOptions off;
        off.alias_resources = false;
        const auto plain = GraphCompiler::compile(g, off);
        check(plain->stats().alias_groups == 0 && plain->stats().bytes_with_aliasing == plain->stats().bytes_without_aliasing, "aliasing can be turned off");

        // Forbidden aliasing and different shapes stay separate.
        GraphDefinition h(make_registry());
        h.registry()->register_type(std::make_shared<FunctionNodeType>("keep", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Graphics;
            d.pins.push_back(in("in"));
            ResourceDesc kept = color();
            kept.alias = AliasPolicy::Forbidden;
            d.pins.push_back(out("out", kept));
        }));
        const NodeId a = add(h, "source", "a");
        const NodeId k1 = add(h, "keep", "k1");
        const NodeId k2 = add(h, "keep", "k2");
        const NodeId k3 = add(h, "keep", "k3");
        const NodeId z = add(h, "sink", "z");
        link(h, a, "out", k1, "in");
        link(h, k1, "out", k2, "in");
        link(h, k2, "out", k3, "in");
        link(h, k3, "out", z, "in");
        const auto forbid = GraphCompiler::compile(h);
        bool k_in_group = false;
        for (const PlannedResource &r : forbid->resources()) k_in_group |= r.name.cpp_string_view().starts_with("k") && r.alias_group != ~0u;
        check(!k_in_group, "an alias-forbidden resource never shares memory");

        // Two resources whose lifetimes are ordered only by position (parallel branches) must not alias.
        GraphDefinition par(make_registry());
        const NodeId s1 = add(par, "source", "s1");
        const NodeId s2 = add(par, "source", "s2");
        const NodeId j = add(par, "join", "j");
        const NodeId end = add(par, "sink", "end");
        link(par, s1, "out", j, "a");
        link(par, s2, "out", j, "b");
        link(par, j, "out", end, "in");
        const auto parallel = GraphCompiler::compile(par);
        check(parallel->find("s1")->level == parallel->find("s2")->level && parallel->stats().alias_groups == 0, "resources of nodes on the same level never alias");
    }

    void queues_and_syncs() {
        GraphDefinition g(make_registry());
        const NodeId s = add(g, "source", "scene");           // graphics
        const NodeId c = add(g, "compute", "cull", {{"async", true}}); // async compute
        const NodeId other = add(g, "source", "other");        // graphics, same level as cull
        const NodeId j = add(g, "join", "join");
        const NodeId t = add(g, "sink", "t");
        link(g, s, "out", c, "in");
        link(g, c, "out", j, "a");
        link(g, other, "out", j, "b");
        link(g, j, "out", t, "in");

        const auto no_async = GraphCompiler::compile(g);
        check(no_async->find("cull")->queue == RHI::QueueClass::Graphics && no_async->stats().queue_syncs == 0, "without async compute everything runs on the graphics queue");

        CompileOptions options;
        options.capabilities.async_compute = true;
        const auto snap = GraphCompiler::compile(g, options);
        check(snap->find("cull")->queue == RHI::QueueClass::Compute && snap->find("cull")->async_queue, "a compute node hinted async moves to the compute queue");
        check(snap->stats().queue_syncs == 2, "compute waits for graphics output and graphics waits for compute output");
        bool values_ok = true;
        for (const QueueSync &q : snap->syncs()) values_ok &= q.value >= 1 && q.signal_queue != q.wait_queue;
        check(values_ok, "syncs carry timeline values and cross queues");
        bool cross_barrier = false;
        for (const PlannedBarrier &b : snap->barriers()) cross_barrier |= b.cross_queue;
        check(cross_barrier, "barriers between queues are flagged as cross-queue");
        check(!snap->queue_batch(RHI::QueueClass::Compute).empty() && snap->queue_batch(RHI::QueueClass::Compute).size() == 1, "each queue gets its batch in order");

        // Automatic async: an `Any` compute node beside graphics work on the same level.
        GraphDefinition a2(make_registry());
        const NodeId src = add(a2, "source", "src");
        const NodeId comp = add(a2, "compute", "auto_cull");
        const NodeId gfx = add(a2, "pass", "gfx");
        const NodeId jn = add(a2, "join", "jn");
        const NodeId end = add(a2, "sink", "end");
        link(a2, src, "out", comp, "in");
        link(a2, src, "out", gfx, "in");
        link(a2, comp, "out", jn, "a");
        link(a2, gfx, "out", jn, "b");
        link(a2, jn, "out", end, "in");
        const auto automatic = GraphCompiler::compile(a2, options);
        check(automatic->find("auto_cull")->queue == RHI::QueueClass::Compute, "an unhinted compute node beside graphics work goes async");
        CompileOptions manual = options;
        manual.auto_async_compute = false;
        check(GraphCompiler::compile(a2, manual)->find("auto_cull")->queue == RHI::QueueClass::Graphics, "automatic async compute can be disabled");

        // A required queue the backend lacks is an error, not a silent downgrade.
        GraphDefinition req(make_registry());
        const NodeId rsrc = add(req, "source", "rsrc");
        const NodeId rc = add(req, "compute", "rc", {{"async", true}, {"require_async", true}});
        const NodeId rt = add(req, "sink", "rt");
        link(req, rsrc, "out", rc, "in");
        link(req, rc, "out", rt, "in");
        check(has_diag(*GraphCompiler::compile(req), "queue-unavailable"), "a required but missing queue is reported");
        check(!GraphCompiler::compile(req, options)->has_errors(), "and honoured when the queue exists");
    }

    void barriers_and_in_place() {
        // writer -> two readers -> in-place modifier -> final reader: the modifier must wait for both readers (anti-dependency).
        GraphDefinition g(make_registry());
        const NodeId w = add(g, "buffer_source", "w");
        const NodeId r1 = add(g, "buffer_reader", "r1");
        const NodeId r2 = add(g, "buffer_reader", "r2");
        const NodeId m = add(g, "modify", "m");
        const NodeId fin = add(g, "buffer_reader", "fin");
        link(g, w, "buf", r1, "buf");
        link(g, w, "buf", r2, "buf");
        link(g, w, "buf", m, "buf");
        link(g, m, "buf_out", fin, "buf");
        const auto snap = GraphCompiler::compile(g);
        check(!snap->has_errors(), "in-place chain compiles");
        const PlannedNode &mn = *snap->find("m");
        check(mn.order > snap->find("r1")->order && mn.order > snap->find("r2")->order, "an in-place update runs after every reader of the version it overwrites");
        check(snap->find("fin")->order > mn.order, "readers of the new version run after the update");
        // One allocation for all versions.
        u32 buf_resources = 0;
        for (const PlannedResource &r : snap->resources()) buf_resources += r.desc.kind == ResourceKind::Buffer ? 1 : 0;
        check(buf_resources == 1 && snap->resources()[0].versions == 2, "an in-place chain is one resource with two versions");
        bool war = false, raw = false;
        for (const PlannedBarrier &b : snap->barriers()) {
            war |= b.hazard == Hazard::WriteAfterRead && b.dst_node == mn.index;
            raw |= b.hazard == Hazard::ReadAfterWrite && b.dst_node == snap->find("r1")->index;
        }
        check(war && raw, "write-after-read and read-after-write barriers are planned");

        // Two nodes updating the same version in place conflict.
        const NodeId m2 = add(g, "modify", "m2");
        const NodeId fin2 = add(g, "buffer_reader", "fin2");
        link(g, w, "buf", m2, "buf");
        link(g, m2, "buf_out", fin2, "buf");
        const auto conflict = GraphCompiler::compile(g);
        check(has_diag(*conflict, "in-place-conflict"), "two in-place updates of one version conflict");
    }

    void temporal_edges() {
        GraphDefinition g(make_registry());
        const NodeId src = add(g, "source", "src");
        const NodeId acc = add(g, "accum", "acc");
        const NodeId t = add(g, "sink", "t");
        link(g, src, "out", acc, "current");
        link(g, acc, "out", acc, "history", ConnectOptions{.temporal_frames = 1});
        link(g, acc, "out", t, "in");
        const auto snap = GraphCompiler::compile(g);
        check(!snap->has_errors() && snap->stats().scheduled == 3, "an explicit temporal self edge is not a cycle");
        bool history = false;
        for (const PlannedResource &r : snap->resources()) history |= r.name == "acc.out" && r.history_slots == 2 && r.desc.lifetime == Lifetime::Persistent && r.alias_group == ~0u;
        check(history, "the producer of a temporal edge keeps history copies and is excluded from aliasing");
        bool age = false;
        for (const PlannedBinding &b : snap->find("acc")->bindings) age |= b.pin == "history" && b.history_age == 1;
        check(age, "the consumer's binding knows it reads the previous execution");
        GraphDefinition bad(make_registry());
        const NodeId a = add(bad, "accum", "a");
        const NodeId s = add(bad, "source", "s");
        link(bad, s, "out", a, "current");
        auto e = bad.connect(a, "out", a, "history");
        check(!e.has_value(), "a same-execution self connection is refused");
    }

    void subgraphs() {
        auto registry = make_registry();
        auto inner = std::make_shared<GraphDefinition>(registry);
        const NodeId blur_a = add(*inner, "pass", "blur_a");
        const NodeId blur_b = add(*inner, "pass", "blur_b");
        link(*inner, blur_a, "out", blur_b, "in");

        GraphDefinition g(registry);
        const NodeId src = add(g, "source", "src");
        auto sub = g.add_subgraph("blur", inner, {{"image", PinDirection::Input, "blur_a", "in"}, {"result", PinDirection::Output, "blur_b", "out"}});
        check(sub.has_value(), "a subgraph node exposes inner pins");
        const NodeId snk = add(g, "sink", "snk");
        link(g, src, "out", *sub, "image");
        link(g, *sub, "result", snk, "in");
        const auto snap = GraphCompiler::compile(g);
        check(!snap->has_errors() && snap->stats().scheduled == 4, "a subgraph is inlined into the plan");
        check(snap->find("blur/blur_a") != nullptr && snap->find("blur/blur_a")->order < snap->find("blur/blur_b")->order && snap->find("blur/blur_b")->order < snap->find("snk")->order,
              "inlined nodes are ordered through the exposed pins");
        check(!g.add_subgraph("bad", inner, {{"x", PinDirection::Input, "blur_a", "missing"}}).has_value(), "exposing a missing inner pin is refused");

        // Editing the library graph afterwards does not change the node already holding it (the inner is shared and immutable to the outer).
        const auto again = GraphCompiler::compile(g, {}, snap);
        check(again->stats().unchanged, "recompiling an unchanged graph returns the previous plan");
    }

    void incremental_compilation() {
        GraphDefinition g(make_registry());
        // Scene cone: 8 nodes. UI cone: separate source + sink.
        NodeId prev = add(g, "source", "scene0");
        for (int i = 1; i < 8; ++i) {
            const NodeId n = add(g, "pass", "scene" + std::to_string(i));
            link(g, prev, "out", n, "in");
            prev = n;
        }
        const NodeId present = add(g, "sink", "present");
        link(g, prev, "out", present, "in");
        const auto first = GraphCompiler::compile(g);
        check(first->stats().recompiled_nodes == 9 && first->stats().reused_nodes == 0, "the first compile analyses every node");

        const auto same = GraphCompiler::compile(g, {}, first);
        check(same->stats().unchanged && same->stats().reused_nodes == 9 && same->plan_hash() == first->plan_hash(), "an unchanged graph reuses everything");

        // A UI contributor adds an independent cone; the scene cone is not recompiled.
        const NodeId ui = add(g, "source", "ui");
        const NodeId ui_sink = add(g, "sink", "ui_present");
        link(g, ui, "out", ui_sink, "in");
        const auto with_ui = GraphCompiler::compile(g, {}, same);
        check(!with_ui->stats().unchanged && with_ui->stats().reused_nodes == 9 && with_ui->stats().recompiled_nodes == 2, "adding a UI cone only analyses the new nodes");
        check(with_ui->stats().scheduled == 11, "the new work is part of the plan");

        // Changing one node recompiles it and what is downstream, not the upstream cone or the UI cone.
        const auto n4 = g.find_node("scene4");
        (void)g.set_property(*n4, "w", i64{512});
        const auto changed = GraphCompiler::compile(g, {}, with_ui);
        check(changed->stats().recompiled_nodes == 5 && changed->stats().reused_nodes == 6, "a change recompiles the node and its downstream cone only");
        check(changed->plan_hash() != with_ui->plan_hash(), "a changed resource shows in the plan hash");

        // The same input in another definition instance gives the same plan.
        const auto copy = g.clone();
        check(GraphCompiler::compile(*copy)->plan_hash() == changed->plan_hash(), "a cloned graph compiles to the same plan");

        // Dynamic resolution: one size source resizes tied resources without touching nodes.
        GraphDefinition d(make_registry());
        d.registry()->register_type(std::make_shared<FunctionNodeType>("scaled", [](NodeDecl &decl, const PropertyBag &) {
            decl.side_effect = true;
            ResourceDesc desc = color(1, 1);
            desc.texture.size_source = "render";
            desc.texture.size_scale = 0.5f;
            decl.pins.push_back(out("out", desc));
            decl.pins.back().exported = true;
        }));
        (void)add(d, "scaled", "scaled");
        CompileOptions sizes;
        sizes.sizes["render"] = RHI::Extent3D{1920, 1080, 1};
        const auto at_1080 = GraphCompiler::compile(d, sizes);
        check(at_1080->resources().size() == 1 && at_1080->resources()[0].desc.texture.extent.width == 960 && at_1080->resources()[0].desc.texture.extent.height == 540, "a size source scales resources");
        sizes.sizes["render"] = RHI::Extent3D{1280, 720, 1};
        const auto at_720 = GraphCompiler::compile(d, sizes, at_1080);
        check(at_720->resources()[0].desc.texture.extent.width == 640 && at_720->stats().reused_nodes == 1, "a resolution change resizes resources and reuses the node analysis");
    }

    void registry_override_and_dot() {
        GraphDefinition g(make_registry());
        const NodeId a = add(g, "source", "a");
        const NodeId s = add(g, "sink", "s");
        link(g, a, "out", s, "in");
        const auto before = GraphCompiler::compile(g);
        // An application replaces "source" with its own implementation that keeps the pin contract.
        g.registry()->register_type(std::make_shared<FunctionNodeType>("source", [](NodeDecl &d, const PropertyBag &) {
            d.kind = NodeKind::Compute;
            d.pins.push_back(out("out", color(64, 64), AccessKind::StorageWrite));
        }));
        check(g.refresh_node_types().size() == 1 && g.edges().size() == 1, "an application can replace a built-in node and keep its connections");
        const auto after = GraphCompiler::compile(g, {}, before);
        check(after->plan_hash() != before->plan_hash() && after->find("a")->decl.kind == NodeKind::Compute, "the replacement shows up in the next plan");
        check(after->to_dot().cpp_string_view().find("digraph") != std::string::npos && after->describe().cpp_string_view().find("level 0") != std::string::npos, "plans can be dumped for tools");
        const auto changed = g.change_node_type(*g.find_node("a"), "pass");
        check(changed.has_value() && changed->dropped.empty() && g.find_node("a") && g.node(*g.find_node("a"))->type == "pass", "change_node_type swaps the implementation and keeps links that still fit");
    }

} // namespace

int main() {
    definition_editing();
    recorder_batches();
    validation_and_cycles();
    order_levels_culling();
    aliasing();
    queues_and_syncs();
    barriers_and_in_place();
    temporal_edges();
    subgraphs();
    incremental_compilation();
    registry_override_and_dot();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GraphCompilerTest: ok\n";
    return 0;
}
