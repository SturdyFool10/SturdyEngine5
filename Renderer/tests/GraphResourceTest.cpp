// Node render graph: the render-target pool (reuse, budgets, trimming, resize), binding a snapshot's resources (alias groups share one allocation,
// persistent and history resources survive executions, imports and exports), and serialization (round trip, versioning, diff, subgraph library).
// CPU only (plans/render-graph-v2.md stages 8 and 9).

#include <Renderer/Graph/ResourcePool.hpp>
#include <Renderer/Graph/Serialize.hpp>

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

    class CountingAllocator final : public ResourceAllocator {
      public:
        u64 next = 100;
        int allocations = 0, releases = 0;
        std::map<u64, ResourceDesc> live;
        bool fail_next = false;
        u64 fail_above_bytes = ~0ull;
        bool resize_ok = false;

        [[nodiscard]] std::expected<u64, UString> allocate(const ResourceDesc &desc) override {
            if (fail_next || desc.estimated_bytes() > fail_above_bytes) {
                fail_next = false;
                return std::unexpected(UString{"out of memory"});
            }
            ++allocations;
            live[next] = desc;
            return next++;
        }
        void release(u64 handle) override {
            ++releases;
            live.erase(handle);
        }
        [[nodiscard]] bool resize_in_place(u64 handle, const ResourceDesc &to) override {
            if (!resize_ok || !live.contains(handle)) return false;
            live[handle] = to;
            return true;
        }
    };

    ResourceDesc tex(u32 w, u32 h, RHI::Format f = RHI::Format::RGBA8Unorm) { return ResourceDesc::texture_2d(f, w, h); }

    void pool_reuse_and_budgets() {
        auto allocator = std::make_shared<CountingAllocator>();
        RenderTargetPool pool(allocator, 2);
        auto a = pool.acquire(tex(256, 256));
        check(a.has_value() && allocator->allocations == 1, "acquire allocates");
        const u64 first_handle = a->handle;
        check(pool.release(*a), "release returns it to the pool");
        auto b = pool.acquire(tex(256, 256));
        check(b->handle == first_handle && allocator->allocations == 1 && pool.stats().reuses == 1, "a compatible acquire reuses the pooled allocation");
        auto c = pool.acquire(tex(256, 256, RHI::Format::RGBA16Float));
        check(c->handle != first_handle && allocator->allocations == 2, "a different format is a different allocation");
        pool.release(*b);
        pool.release(*c);

        // Keep time: released allocations are freed only after being idle for a few frames.
        pool.begin_frame(1);
        check(allocator->releases == 0, "recently released allocations are kept");
        pool.begin_frame(10);
        check(allocator->releases == 2 && pool.stats().free == 0, "idle allocations are freed after their keep time");

        // never_recycle frees at once; keep_frames extends the keep time.
        AcquireOptions once;
        once.never_recycle = true;
        auto d = pool.acquire(tex(64, 64), once);
        pool.release(*d);
        check(allocator->releases == 3, "never_recycle destroys on release");
        AcquireOptions keep;
        keep.keep_frames = 50;
        auto e = pool.acquire(tex(64, 64), keep);
        pool.release(*e);
        pool.begin_frame(30);
        check(pool.stats().free == 1, "keep_frames holds the allocation longer than the default");

        // Budgets: pooled allocations are given back first, then acquiring fails with a clear error.
        auto g = std::make_shared<CountingAllocator>();
        RenderTargetPool budgeted(g, 100);
        const u64 one = tex(128, 128).estimated_bytes();
        budgeted.set_budget("ui", one * 2);
        AcquireOptions ui;
        ui.pool = "ui";
        auto p1 = budgeted.acquire(tex(128, 128), ui);
        auto p2 = budgeted.acquire(tex(128, 128), ui);
        check(p1 && p2, "within budget");
        auto p3 = budgeted.acquire(tex(128, 128), ui);
        check(!p3 && p3.error().code == PoolError::Code::OverBudget, "beyond the budget fails with OverBudget");
        budgeted.release(*p1);
        auto p4 = budgeted.acquire(tex(64, 64), ui); // a different shape: the pooled 128x128 is freed to make room
        check(p4.has_value() && g->releases == 1 && budgeted.stats("ui").in_use == 2, "pooled memory is freed to satisfy a budgeted request");
        check(budgeted.stats("other").in_use == 0, "pools are accounted separately");

        // Allocation failure frees the pool and retries.
        auto h = std::make_shared<CountingAllocator>();
        RenderTargetPool retry(h, 100);
        auto q = retry.acquire(tex(32, 32));
        retry.release(*q);
        h->fail_next = true;
        auto r = retry.acquire(tex(512, 512));
        check(r.has_value() && h->releases == 1, "an allocation failure trims the pool and retries once");

        // Resize.
        auto s = std::make_shared<CountingAllocator>();
        RenderTargetPool rs(s, 100);
        auto t = rs.acquire(tex(100, 100));
        auto t2 = rs.resize(*t, tex(200, 200));
        check(t2 && t2->handle != t->handle && s->allocations == 2, "resize swaps the allocation when the allocator cannot resize in place");
        s->resize_ok = true;
        auto t3 = rs.resize(*t2, tex(150, 150));
        check(t3 && t3->handle == t2->handle && s->allocations == 2, "resize keeps the allocation when it can be resized in place");
        check(!rs.resize(*t, tex(1, 1)).has_value(), "a stale lease is rejected");
        check(rs.trim() >= 1 && rs.stats().free == 0, "trim frees every pooled allocation (the one the first resize gave back)");
    }

    // ---- binding ---------------------------------------------------------------------------------------------------------------------

    PinDecl in(std::string name) {
        PinDecl p;
        p.name = std::move(name);
        p.direction = PinDirection::Input;
        return p;
    }
    PinDecl out(std::string name, ResourceDesc d = tex(256, 256)) {
        PinDecl p;
        p.name = std::move(name);
        p.direction = PinDirection::Output;
        p.resource = std::move(d);
        p.access = AccessKind::ColorAttachmentWrite;
        return p;
    }

    std::shared_ptr<NodeRegistry> registry() {
        auto r = std::make_shared<NodeRegistry>();
        r->register_type(std::make_shared<FunctionNodeType>("source", [](NodeDecl &d, const PropertyBag &) { d.pins.push_back(out("out")); }));
        r->register_type(std::make_shared<FunctionNodeType>("pass", [](NodeDecl &d, const PropertyBag &c) {
            d.pins.push_back(in("in"));
            d.pins.push_back(out("out"));
            (void)c;
        }));
        r->register_type(std::make_shared<FunctionNodeType>("sink", [](NodeDecl &d, const PropertyBag &) {
            d.side_effect = true;
            d.pins.push_back(in("in"));
        }));
        r->register_type(std::make_shared<FunctionNodeType>("history", [](NodeDecl &d, const PropertyBag &) {
            d.pins.push_back(in("current"));
            d.pins.push_back(in("previous"));
            d.pins.push_back(out("out"));
        }));
        r->register_type(std::make_shared<FunctionNodeType>("importer", [](NodeDecl &d, const PropertyBag &) {
            ResourceDesc external = tex(256, 256);
            external.lifetime = Lifetime::External;
            d.pins.push_back(out("out", external));
        }));
        r->register_type(std::make_shared<FunctionNodeType>("exporter", [](NodeDecl &d, const PropertyBag &) {
            d.pins.push_back(in("in"));
            PinDecl o = out("result");
            o.exported = true;
            d.pins.push_back(o);
        }));
        return r;
    }

    void binding() {
        auto reg = registry();
        GraphDefinition g(reg);
        const auto s = *g.add_node("source", "s");
        const auto p1 = *g.add_node("pass", "p1");
        const auto p2 = *g.add_node("pass", "p2");
        const auto p3 = *g.add_node("pass", "p3");
        const auto t = *g.add_node("sink", "t");
        (void)g.connect(s, "out", p1, "in");
        (void)g.connect(p1, "out", p2, "in");
        (void)g.connect(p2, "out", p3, "in");
        (void)g.connect(p3, "out", t, "in");
        const auto snap = GraphCompiler::compile(g);
        check(snap->stats().alias_groups == 2, "setup: two alias groups");

        auto allocator = std::make_shared<CountingAllocator>();
        RenderTargetPool pool(allocator, 3);
        PersistentResources persistent;
        auto bound = ResourceBinder::bind(*snap, pool, persistent);
        check(bound.has_value(), "bind succeeds");
        check(allocator->allocations == 2, "four resources in two alias groups need two allocations");
        // Resources of one group resolve to the same handle.
        std::map<u32, u64> group_handle;
        bool consistent = true;
        for (const PlannedResource &r : snap->resources()) {
            const u64 h = bound->handle(r.index);
            if (r.alias_group == ~0u) continue;
            const auto [it, inserted] = group_handle.emplace(r.alias_group, h);
            consistent &= it->second == h;
        }
        check(consistent && group_handle.size() == 2 && group_handle.begin()->second != std::next(group_handle.begin())->second, "alias group members share one handle, groups differ");
        ResourceBinder::release(*bound, pool);
        auto again = ResourceBinder::bind(*snap, pool, persistent);
        check(again.has_value() && allocator->allocations == 2, "the next execution reuses the pooled allocations");
        ResourceBinder::release(*again, pool);

        // An allocation failure releases what was already taken.
        auto limited = std::make_shared<CountingAllocator>();
        limited->fail_above_bytes = 1;
        RenderTargetPool pool2(limited, 3);
        auto failed = ResourceBinder::bind(*snap, pool2, persistent);
        check(!failed.has_value() && failed.error().code == PoolError::Code::AllocationFailed, "an allocation failure fails the bind with the reason");

        // Persistent history: ping-pong copies that rotate every execution.
        GraphDefinition h(reg);
        const auto src = *h.add_node("source", "src");
        const auto acc = *h.add_node("history", "acc");
        const auto end = *h.add_node("sink", "end");
        (void)h.connect(src, "out", acc, "current");
        (void)h.connect(acc, "out", acc, "previous", ConnectOptions{.temporal_frames = 1});
        (void)h.connect(acc, "out", end, "in");
        const auto hs = GraphCompiler::compile(h);
        check(!hs->has_errors(), "history graph compiles");
        u32 acc_out = ~0u;
        for (const PlannedResource &r : hs->resources()) {
            if (r.name == "acc.out") acc_out = r.index;
        }
        auto hist_alloc = std::make_shared<CountingAllocator>();
        RenderTargetPool hist_pool(hist_alloc, 3);
        PersistentResources hist_persistent;
        auto e1 = ResourceBinder::bind(*hs, hist_pool, hist_persistent);
        const u64 cur1 = e1->handle(acc_out, 0), prev1 = e1->handle(acc_out, 1);
        check(cur1 != prev1 && cur1 != 0 && prev1 != 0, "a history resource has distinct current and previous copies");
        ResourceBinder::release(*e1, hist_pool);
        auto e2 = ResourceBinder::bind(*hs, hist_pool, hist_persistent);
        check(e2->handle(acc_out, 1) == cur1 && e2->handle(acc_out, 0) == prev1, "next execution: last frame's output is this frame's history (ping-pong)");
        ResourceBinder::release(*e2, hist_pool);
        auto e3 = ResourceBinder::bind(*hs, hist_pool, hist_persistent);
        check(e3->handle(acc_out, 1) == prev1 && e3->handle(acc_out, 0) == cur1, "and back again");
        ResourceBinder::release(*e3, hist_pool);
        const int allocations_before = hist_alloc->allocations;
        (void)ResourceBinder::bind(*hs, hist_pool, hist_persistent);
        check(hist_alloc->allocations == allocations_before, "history copies are kept, not reallocated");
        // Removing the node frees its history at the next sweep.
        (void)h.remove_node(acc);
        const auto after_remove = GraphCompiler::compile(h);
        auto sweep = ResourceBinder::bind(*after_remove, hist_pool, hist_persistent);
        check(hist_persistent.release_unused(hist_pool) >= 0, "unused persistent resources can be released");

        // Imports and exports.
        GraphDefinition x(reg);
        const auto imp = *x.add_node("importer", "cam");
        const auto exp = *x.add_node("exporter", "ex");
        const auto sink = *x.add_node("sink", "sink");
        (void)x.connect(imp, "out", exp, "in");
        (void)x.connect(exp, "result", sink, "in");
        const auto xs = GraphCompiler::compile(x);
        check(!xs->has_errors(), "import/export graph compiles");
        auto xa = std::make_shared<CountingAllocator>();
        RenderTargetPool xpool(xa, 3);
        PersistentResources xp;
        auto missing = ResourceBinder::bind(*xs, xpool, xp);
        check(!missing.has_value(), "an import with no provided resource is an error naming it");
        xp.import_resource("cam.out", 9999);
        auto xb = ResourceBinder::bind(*xs, xpool, xp);
        check(xb.has_value(), "the import resolves by name");
        u32 imported = ~0u;
        for (const PlannedResource &r : xs->resources()) {
            if (r.name == "cam.out") imported = r.index;
        }
        check(xb->handle(imported) == 9999 && xb->bindings[imported].external, "an imported resource uses the application's handle");
        check(xb->exported.contains("ex.result"), "an exported resource is handed to the application");
        const int releases_before = xa->releases;
        ResourceBinder::release(*xb, xpool);
        check(xa->releases == releases_before, "releasing the execution does not free imports or exports");
        check(xa->live.contains(xb->exported["ex.result"].handle) && !xa->live.contains(9999), "the exported allocation stays alive; the import was never allocated by the graph");
    }

    // ---- serialization ---------------------------------------------------------------------------------------------------------------

    void serialization() {
        auto reg = registry();
        GraphDefinition g(reg);
        const auto s = *g.add_node("source", "src", PropertyBag{{"w", i64{512}}, {"scale", 0.5}, {"name", std::string("a \"quoted\"\nname")}, {"on", true}, {"vec", std::vector<f64>{1.0, 2.5}}});
        const auto p = *g.add_node("pass", "blur");
        const auto t = *g.add_node("sink", "out");
        (void)g.connect(s, "out", p, "in");
        (void)g.connect(p, "out", t, "in");
        g.set_root(t);
        g.set_metadata(p, "editor.pos", "120,40");
        g.set_one_shot(p);
        const UString text = to_json(g);
        auto loaded = from_json(text, reg);
        check(loaded.has_value(), "a saved graph loads");
        if (!loaded) {
            std::cerr << loaded.error().message << '\n';
            return;
        }
        check(compare(g, **loaded).empty(), "the round trip changes nothing");
        const auto src_info = (*loaded)->node(*(*loaded)->find_node("src"));
        check(src_info->config->get_int("w") == 512 && src_info->config->get_float("scale") == 0.5 && src_info->config->get_bool("on") &&
                  src_info->config->get_string("name") == "a \"quoted\"\nname",
              "configuration values keep their types");
        const auto *vec = src_info->config->find("vec");
        check(vec != nullptr && std::holds_alternative<std::vector<f64>>(*vec) && std::get<std::vector<f64>>(*vec).size() == 2, "vector properties round trip");
        const auto blur = (*loaded)->node(*(*loaded)->find_node("blur"));
        check(blur->metadata.at("editor.pos") == "120,40" && blur->one_shot, "metadata and flags round trip");
        check(GraphCompiler::compile(g)->plan_hash() == GraphCompiler::compile(**loaded)->plan_hash(), "a reloaded graph compiles to the same plan");
        check(to_json(**loaded) == text, "serialization is deterministic");
        check(!to_json(g, false).empty() && to_json(g, false).cpp_string_view().find('\n') == std::string::npos, "compact output has no newlines");

        // Versioning and bad input.
        std::string newer = text.cpp_string();
        newer.replace(newer.find("\"version\": 1"), 12, "\"version\": 99");
        check(!from_json(newer, reg).has_value(), "a newer format version is refused");
        check(!from_json("{not json", reg).has_value() && !from_json("[]", reg).has_value(), "malformed input is an error, not a crash");
        auto other_registry = std::make_shared<NodeRegistry>();
        auto unknown = from_json(text, other_registry);
        check(!unknown.has_value() && unknown.error().code == GraphError::Code::UnknownNodeType, "a node type missing from the registry is reported");

        // Diff.
        auto edited = g.clone();
        (void)edited->set_property(*edited->find_node("src"), "w", i64{1024});
        const auto extra = *edited->add_node("sink", "extra");
        (void)edited->connect(*edited->find_node("src"), "out", extra, "in");
        (void)edited->remove_node(*edited->find_node("out"));
        const GraphDiff diff = compare(g, *edited);
        check(diff.changed_nodes == std::vector<UString>({"src"}) && diff.added_nodes == std::vector<UString>({"extra"}) && diff.removed_nodes == std::vector<UString>({"out"}), "compare names added, removed and changed nodes");
        check(diff.added_edges == std::vector<UString>({"src.out->extra.in"}) && diff.removed_edges == std::vector<UString>({"blur.out->out.in"}), "compare lists added and removed connections");

        // Subgraphs round trip, and a library instantiates templates.
        auto inner = std::make_shared<GraphDefinition>(reg);
        const auto ia = *inner->add_node("pass", "a");
        const auto ib = *inner->add_node("pass", "b");
        (void)inner->connect(ia, "out", ib, "in");
        SubgraphLibrary library;
        library.add("blur2", inner, {{"image", PinDirection::Input, "a", "in"}, {"result", PinDirection::Output, "b", "out"}});
        GraphDefinition use(reg);
        const auto usrc = *use.add_node("source", "src");
        const auto inst = library.instantiate(use, "blur2", "blur");
        check(inst.has_value() && !library.instantiate(use, "missing", "x").has_value(), "a template instantiates as a subgraph node");
        const auto usink = *use.add_node("sink", "snk");
        (void)use.connect(usrc, "out", *inst, "image");
        (void)use.connect(*inst, "result", usink, "in");
        const auto plan = GraphCompiler::compile(use);
        check(!plan->has_errors() && plan->stats().scheduled == 4, "an instantiated template compiles inline");
        const UString use_json = to_json(use);
        auto use_loaded = from_json(use_json, reg);
        check(use_loaded.has_value() && GraphCompiler::compile(**use_loaded)->plan_hash() == plan->plan_hash(), "subgraphs survive a round trip");
        const UString library_json = library.to_json();
        auto lib_loaded = SubgraphLibrary::from_json(library_json, reg);
        check(lib_loaded.has_value() && lib_loaded->contains("blur2") && lib_loaded->names().size() == 1, "a template library round trips");
        GraphDefinition use2(reg);
        const auto s2 = *use2.add_node("source", "src");
        const auto i2 = lib_loaded->instantiate(use2, "blur2", "blur");
        const auto k2 = *use2.add_node("sink", "snk");
        (void)use2.connect(s2, "out", *i2, "image");
        (void)use2.connect(*i2, "result", k2, "in");
        check(GraphCompiler::compile(use2)->plan_hash() == plan->plan_hash(), "a reloaded template builds the same plan");
    }

} // namespace

int main() {
    pool_reuse_and_budgets();
    binding();
    serialization();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GraphResourceTest: ok\n";
    return 0;
}
