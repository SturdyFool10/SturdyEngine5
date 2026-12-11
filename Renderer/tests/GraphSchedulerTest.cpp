// Node render graph: the fire-and-forget scheduler, execution handles and their stages, cancellation, in-flight limits, failure policies, the
// asynchronous pipeline service (dedup, priorities, cancellation, persistent cache, batches), missing-shader policies, concurrent contribution
// and snapshot immutability. CPU only: the backend is a fake that runs the nodes and completes on command (plans/render-graph-v2.md stages 5-7).

#include <Renderer/Graph/Scheduler.hpp>

#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

    using namespace SFT;
    using namespace SFT::Renderer::Graph;
    using namespace std::chrono_literals;

    std::atomic<int> g_failures{0};
    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
    }

    template <class Pred>
    bool wait_until(Pred &&pred, std::chrono::milliseconds timeout = 5000ms) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            std::this_thread::sleep_for(500us);
        }
        return pred();
    }

    struct Gate {
        std::mutex m;
        std::condition_variable cv;
        bool open = false;
        void wait() {
            std::unique_lock lock(m);
            cv.wait(lock, [&] { return open; });
        }
        void release() {
            {
                std::lock_guard lock(m);
                open = true;
            }
            cv.notify_all();
        }
    };

    ResourceDesc color() { return ResourceDesc::texture_2d(RHI::Format::RGBA8Unorm, 64, 64, RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled); }

    PinDecl in_pin(std::string name, bool optional = false) {
        PinDecl p;
        p.name = std::move(name);
        p.direction = PinDirection::Input;
        p.optional = optional;
        return p;
    }
    PinDecl out_pin(std::string name) {
        PinDecl p;
        p.name = std::move(name);
        p.direction = PinDirection::Output;
        p.resource = color();
        p.access = AccessKind::ColorAttachmentWrite;
        return p;
    }

    /// The key a request for `label` gets from the pipeline service (what a node declares it needs).
    PipelineKey key_for(const std::string &label, const std::string &logical = {}, u64 source = 1) {
        PipelineIdentity identity;
        identity.label = label;
        identity.logical_name = logical.empty() ? label : logical;
        identity.source_hash = source;
        return identity.key();
    }

    /// Records what ran, in order.
    struct Log {
        std::mutex m;
        std::vector<std::string> entries;
        void add(std::string s) {
            std::lock_guard lock(m);
            entries.push_back(std::move(s));
        }
        std::vector<std::string> snapshot() {
            std::lock_guard lock(m);
            return entries;
        }
        bool ran(const std::string &s) {
            std::lock_guard lock(m);
            return std::ranges::find(entries, s) != entries.end();
        }
        void clear() {
            std::lock_guard lock(m);
            entries.clear();
        }
    };

    /// A backend that runs the nodes through `run_nodes` and completes the GPU side on command.
    class FakeBackend final : public ExecutionBackend {
      public:
        Capabilities caps;
        std::atomic<int> submits{0};
        std::atomic<bool> auto_complete{false};
        std::atomic<bool> fail_submit{false};
        std::mutex m;
        std::vector<std::function<void(std::expected<void, std::string>)>> waiting;
        std::vector<usize> wait_on_counts;
        std::vector<RunReport> reports;
        std::atomic<bool> device_lost_called{false};

        [[nodiscard]] Capabilities capabilities() const override { return caps; }

        [[nodiscard]] std::expected<Submission, std::string> submit(SubmitContext &context) override {
            if (fail_submit.load()) return std::unexpected(std::string("device error"));
            RunEnvironment env;
            env.execution_index = context.execution_index;
            env.frame_index = context.frame_index;
            env.defer_until_complete = context.defer_until_complete;
            RunReport report = run_nodes(context.snapshot, context.runs, env);
            if (context.diagnostics != nullptr) {
                for (const Diagnostic &d : report.diagnostics) context.diagnostics->push_back(d);
            }
            {
                std::lock_guard lock(m);
                wait_on_counts.push_back(context.wait_on.size());
                reports.push_back(report);
            }
            if (report.execution_failed) return std::unexpected(report.message);
            ++submits;
            return Submission{std::make_shared<int>(static_cast<int>(context.execution_index))};
        }

        void on_complete(const Submission &, std::function<void(std::expected<void, std::string>)> done) override {
            if (auto_complete.load()) {
                done({});
                return;
            }
            std::lock_guard lock(m);
            waiting.push_back(std::move(done));
        }

        void device_lost() override { device_lost_called = true; }

        usize pending() {
            std::lock_guard lock(m);
            return waiting.size();
        }
        void complete_next(std::expected<void, std::string> result = {}) {
            std::function<void(std::expected<void, std::string>)> fn;
            {
                std::lock_guard lock(m);
                if (waiting.empty()) return;
                fn = std::move(waiting.front());
                waiting.erase(waiting.begin());
            }
            fn(std::move(result));
        }
        void complete_all() {
            while (pending() != 0) complete_next();
        }
    };

    /// Jobs queue up here instead of running, so a test can look at the state between "accepted" and "processed".
    struct ManualPost {
        std::mutex m;
        std::vector<std::function<void()>> jobs;
        void operator()(std::function<void()> job) {
            std::lock_guard lock(m);
            jobs.push_back(std::move(job));
        }
        usize run_all() {
            usize n = 0;
            for (;;) {
                std::function<void()> job;
                {
                    std::lock_guard lock(m);
                    if (jobs.empty()) return n;
                    job = std::move(jobs.front());
                    jobs.erase(jobs.begin());
                }
                job();
                ++n;
            }
        }
        usize size() {
            std::lock_guard lock(m);
            return jobs.size();
        }
    };

    struct Rig {
        std::shared_ptr<NodeRegistry> registry = std::make_shared<NodeRegistry>();
        std::shared_ptr<GraphDefinition> graph = std::make_shared<GraphDefinition>(registry);
        std::shared_ptr<FakeBackend> backend = std::make_shared<FakeBackend>();
        std::shared_ptr<Log> log = std::make_shared<Log>();
        std::shared_ptr<PipelineService> pipelines;

        Rig() {
            auto log_ptr = log;
            // "work": optional config `fail` (execute error), `needs` (pipeline label), `policy`, `failure`; ports in/out; always logs its name.
            registry->register_type(std::make_shared<FunctionNodeType>(
                "work",
                [](NodeDecl &d, const PropertyBag &c) {
                    d.kind = NodeKind::Graphics;
                    if (c.get_bool("has_in", true)) d.pins.push_back(in_pin("in", c.get_bool("optional_in")));
                    if (c.get_bool("has_out", true)) d.pins.push_back(out_pin("out"));
                    d.side_effect = c.get_bool("effect");
                    d.failure = static_cast<FailurePolicy>(c.get_int("failure", 0));
                    d.missing_shader = static_cast<MissingShaderPolicy>(c.get_int("policy", 0));
                    if (const std::string need = c.get_string("needs"); !need.empty()) {
                        PipelineRequirement req;
                        req.key = key_for(need);
                        req.logical_name = need;
                        if (const std::string fb = c.get_string("fallback"); !fb.empty()) req.fallback = key_for(fb);
                        d.pipelines.push_back(req);
                    }
                },
                [log_ptr](ExecuteContext &ctx) -> NodeResult {
                    std::string entry(ctx.node_path);
                    for (const PipelineKey &k : ctx.pipelines) entry += "[" + k.label + "]";
                    for (const ResolvedPin &p : ctx.pins) {
                        if (p.direction == PinDirection::Input && !p.connected) entry += "(no " + p.name + ")";
                    }
                    log_ptr->add(entry);
                    if (ctx.config->get_bool("fail")) return std::unexpected(NodeError{NodeError::Code::Failed, "boom"});
                    return {};
                }));
            backend->auto_complete = false;
        }

        void make_scheduler(std::unique_ptr<GraphScheduler> &out, u32 max_in_flight = 2, std::function<void(std::function<void()>)> post = {}) {
            SchedulerConfig config;
            config.backend = backend;
            config.pipelines = pipelines;
            config.max_in_flight = max_in_flight;
            config.post = std::move(post);
            out = std::make_unique<GraphScheduler>(graph, std::move(config));
        }

        NodeId add(std::string name, PropertyBag cfg = {}) {
            auto id = graph->add_node("work", std::move(name), std::move(cfg));
            check(id.has_value(), "add_node");
            return id ? *id : NodeId{};
        }
        void link(NodeId a, NodeId b, std::string_view to_pin = "in") { check(graph->connect(a, "out", b, to_pin).has_value(), "connect"); }
    };

    // -------------------------------------------------------------------------------------------------------------------------------

    void stages_and_fire_and_forget() {
        Rig rig;
        const NodeId a = rig.add("a", {{"has_in", false}});
        const NodeId s = rig.add("sink", {{"effect", true}, {"has_out", false}});
        rig.link(a, s);
        ManualPost post;
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched, 2, std::ref(post));

        const ExecutionHandle h = sched->flush();
        check(h.valid() && h.accepted().is_done(), "flush returns an accepted handle immediately");
        check(!h.compiled().is_done() && !h.submitted().is_done() && !h.gpu_complete().is_done(), "nothing else has happened before the work is processed");
        check(rig.log->snapshot().empty() && h.stage() == ExecutionStage::Accepted, "the caller was not made to wait for compilation or execution");
        post.run_all();
        check(h.compiled().is_done() && h.submitted().is_done() && !h.gpu_complete().is_done(), "compile and submit happen without waiting for the GPU");
        check(h.stage() == ExecutionStage::Submitted && h.snapshot() && h.snapshot()->stats().scheduled == 2, "the handle exposes the compiled plan");
        check(rig.log->snapshot() == std::vector<std::string>({"a", "sink"}), "nodes ran in dependency order");
        check(!h.cancel(), "a submitted execution can no longer be cancelled");
        bool called = false;
        h.on_finished([&](const ExecutionResult &r) { called = r.outcome == ExecutionOutcome::Complete; });
        check(!called && !h.finished(), "on_finished waits for the GPU");
        rig.backend->complete_all();
        check(h.gpu_complete().is_done() && h.finished() && called && h.result().outcome == ExecutionOutcome::Complete, "GPU completion finishes the execution and runs callbacks");
        bool late = false;
        h.on_finished([&](const ExecutionResult &r) { late = r.outcome == ExecutionOutcome::Complete; });
        check(late, "a callback registered after completion runs immediately");
    }

    void cancellation_and_limits() {
        Rig rig;
        const NodeId a = rig.add("a", {{"has_in", false}, {"effect", true}});
        (void)a;
        ManualPost post;
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched, 2, std::ref(post));

        const ExecutionHandle h1 = sched->flush();
        check(h1.cancel(), "work that was accepted but not processed can be cancelled");
        post.run_all();
        check(h1.finished() && h1.result().outcome == ExecutionOutcome::Cancelled && rig.backend->submits == 0 && h1.gpu_complete().is_done(), "a cancelled execution never reaches the backend and still completes its awaitables");
        check(sched->stats().cancelled == 1, "cancellation is counted");

        // In-flight limit: the third queued execution waits for a slot without blocking the caller.
        const ExecutionHandle e1 = sched->flush(), e2 = sched->flush(), e3 = sched->flush();
        check(post.size() == 2 && sched->stats().queued == 1, "only max_in_flight executions start; the rest queue");
        post.run_all();
        check(rig.backend->submits == 2 && !e3.compiled().is_done(), "the queued execution has not started");
        rig.backend->complete_next();
        post.run_all();
        check(e1.finished() && e3.submitted().is_done() && rig.backend->submits == 3, "finishing one execution starts the queued one");
        rig.backend->complete_all();
        check(e2.finished() && e3.finished() && sched->stats().in_flight == 0, "all executions finish");

        // Dependency chaining: B starts after A has been submitted and the GPU is told to wait.
        const ExecutionHandle first = sched->flush();
        SubmitOptions chained;
        chained.after = {first};
        const ExecutionHandle second = sched->flush(chained);
        post.run_all();
        post.run_all();
        check(first.submitted().is_done() && second.submitted().is_done(), "a chained execution follows its predecessor");
        check(!rig.backend->wait_on_counts.empty() && rig.backend->wait_on_counts.back() == 1, "the backend is told which submission to wait for");
        rig.backend->complete_all();

        // A chained execution whose predecessor was cancelled is failed, not stuck.
        const ExecutionHandle doomed = sched->flush();
        SubmitOptions after_doomed;
        after_doomed.after = {doomed};
        const ExecutionHandle orphan = sched->flush(after_doomed);
        check(doomed.cancel(), "cancel the predecessor");
        post.run_all();
        post.run_all();
        check(orphan.finished() && orphan.result().outcome == ExecutionOutcome::Failed, "an execution that depends on a cancelled one fails instead of waiting forever");
    }

    void failures_and_policies() {
        Rig rig;
        // chain: src -> flaky -> consumer(sink); plus an unrelated sink.
        const NodeId src = rig.add("src", {{"has_in", false}});
        const NodeId flaky = rig.add("flaky", {{"fail", true}, {"failure", i64{1}}}); // SkipNode
        const NodeId consumer = rig.add("consumer", {{"effect", true}, {"has_out", false}});
        const NodeId other = rig.add("other", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        rig.link(src, flaky);
        rig.link(flaky, consumer);
        (void)other;
        rig.backend->auto_complete = true;
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched);

        ExecutionHandle h = sched->flush();
        check(h.wait(ExecutionStage::GpuComplete) && h.result().outcome == ExecutionOutcome::Complete, "a failing SkipNode node does not fail the execution");
        check(rig.log->ran("other") && rig.log->ran("flaky") && !rig.log->ran("consumer"), "unrelated work runs and the dependent of the failed node is skipped");
        bool reported = false;
        for (const Diagnostic &d : h.result().diagnostics) reported |= d.code == "node-failed" && d.node == "flaky";
        check(reported, "the failure is reported as a diagnostic");

        // FailExecution (default) fails the whole execution.
        (void)sched->definition()->set_property(flaky, "failure", i64{0});
        rig.log->clear();
        h = sched->flush();
        check(h.wait(ExecutionStage::GpuComplete) && h.result().outcome == ExecutionOutcome::Failed && h.result().message.find("flaky") != std::string::npos, "FailExecution fails the execution and names the node");

        // OptionalEffect: a dependent with the output as an *optional* input still runs; a mandatory one does not.
        Rig rig2;
        const NodeId s2 = rig2.add("src", {{"has_in", false}});
        const NodeId f2 = rig2.add("flaky", {{"fail", true}, {"failure", i64{2}}});
        const NodeId opt = rig2.add("opt", {{"effect", true}, {"has_out", false}, {"optional_in", true}});
        const NodeId req = rig2.add("req", {{"effect", true}, {"has_out", false}});
        rig2.link(s2, f2);
        rig2.link(f2, opt);
        rig2.link(f2, req);
        rig2.backend->auto_complete = true;
        std::unique_ptr<GraphScheduler> sched2;
        rig2.make_scheduler(sched2);
        const ExecutionHandle h2 = sched2->flush();
        check(h2.wait(ExecutionStage::GpuComplete), "optional-effect execution finishes");
        check(rig2.log->ran("opt(no in)") && !rig2.log->ran("req"), "an optional-effect failure leaves optional consumers running (with the pin unconnected) and skips mandatory ones");

        // Backend failure.
        Rig rig3;
        (void)rig3.add("n", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        rig3.backend->fail_submit = true;
        std::unique_ptr<GraphScheduler> sched3;
        rig3.make_scheduler(sched3);
        const ExecutionHandle h3 = sched3->flush();
        check(h3.wait(ExecutionStage::GpuComplete) && h3.result().outcome == ExecutionOutcome::Failed && h3.result().message == "device error" && sched3->stats().failed == 1, "a backend submit error fails the execution with its reason");
        rig3.backend->fail_submit = false;
        rig3.backend->auto_complete = true;
        const ExecutionHandle h3b = sched3->flush();
        check(h3b.wait(ExecutionStage::GpuComplete) && h3b.result().outcome == ExecutionOutcome::Complete, "the scheduler keeps working after a failure");

        // Device loss reported through the completion callback fails that execution; the scheduler drops cached plans.
        Rig rig4;
        (void)rig4.add("n", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        std::unique_ptr<GraphScheduler> sched4;
        rig4.make_scheduler(sched4);
        const ExecutionHandle h4 = sched4->flush();
        check(h4.wait(ExecutionStage::Submitted), "submitted before loss");
        sched4->notify_device_lost();
        rig4.backend->complete_next(std::unexpected(std::string("device lost")));
        check(h4.wait(ExecutionStage::GpuComplete) && h4.result().outcome == ExecutionOutcome::Failed && rig4.backend->device_lost_called.load() && sched4->last_snapshot() == nullptr,
              "device loss completes outstanding handles with an error and clears cached plans");
    }

    void one_shot_and_roots() {
        Rig rig;
        rig.backend->auto_complete = true;
        const NodeId keep = rig.add("keep", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        const NodeId once = rig.add("once", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        rig.graph->set_one_shot(once);
        (void)keep;
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched);
        ExecutionHandle h = sched->frame_boundary(7);
        check(h.wait(ExecutionStage::GpuComplete) && rig.log->ran("keep") && rig.log->ran("once"), "the frame boundary runs everything contributed");
        check(rig.graph->node_count() == 1 && !rig.graph->node(once).has_value(), "one-shot nodes are removed once submitted (fire and forget)");
        rig.log->clear();
        h = sched->frame_boundary(8);
        check(h.wait(ExecutionStage::GpuComplete) && rig.log->snapshot() == std::vector<std::string>({"keep"}), "persistent nodes run again, one-shot ones do not");

        // flush_nodes runs only a cone.
        Rig r2;
        r2.backend->auto_complete = true;
        const NodeId p = r2.add("p", {{"has_in", false}});
        const NodeId q = r2.add("q", {{"effect", true}, {"has_out", false}});
        const NodeId z = r2.add("z", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        r2.link(p, q);
        (void)z;
        std::unique_ptr<GraphScheduler> s2;
        r2.make_scheduler(s2);
        const NodeId roots[] = {q};
        const ExecutionHandle part = s2->flush_nodes(roots);
        check(part.wait(ExecutionStage::GpuComplete) && r2.log->ran("p") && r2.log->ran("q") && !r2.log->ran("z"), "flush_nodes executes one part of the graph");

        // An isolated graph executes on its own.
        auto isolated = std::make_shared<GraphDefinition>(r2.registry);
        (void)isolated->add_node("work", "iso", PropertyBag{{"has_in", false}, {"effect", true}, {"has_out", false}});
        r2.log->clear();
        const ExecutionHandle iso = s2->execute(isolated);
        check(iso.wait(ExecutionStage::GpuComplete) && r2.log->snapshot() == std::vector<std::string>({"iso"}), "execute() runs an isolated graph with its own handle");
    }

    void deferred_release_and_immutability() {
        Rig rig;
        // A node that defers a release until the GPU is done.
        std::atomic<int> released{0};
        rig.registry->register_type(std::make_shared<FunctionNodeType>(
            "holder", [](NodeDecl &d, const PropertyBag &) { d.side_effect = true; },
            [&released](ExecuteContext &ctx) -> NodeResult {
                ctx.defer_until_complete([&released]() { ++released; });
                return {};
            }));
        (void)rig.graph->add_node("holder", "h");
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched);
        const ExecutionHandle h = sched->flush();
        check(h.wait(ExecutionStage::Submitted) && released == 0, "releases wait for the GPU");

        // Edit the definition while the execution is in flight: its snapshot is untouched.
        const std::shared_ptr<const GraphSnapshot> snap = h.snapshot();
        const NodeId hid = *rig.graph->find_node("h");
        (void)rig.graph->remove_node(hid);
        (void)rig.add("replacement", {{"has_in", false}, {"effect", true}, {"has_out", false}});
        check(snap->find("h") != nullptr && snap->find("h")->node_type != nullptr && snap->stats().scheduled == 1, "an in-flight snapshot is unaffected by edits to the definition");
        rig.backend->complete_all();
        check(h.wait(ExecutionStage::GpuComplete) && released == 1, "deferred releases run when the GPU finishes");
    }

    // ---- pipeline service ------------------------------------------------------------------------------------------------------------

    struct ServiceRig {
        std::atomic<int> compiles{0}, creates{0};
        std::mutex m;
        std::vector<std::string> compile_order;
        std::shared_ptr<Gate> gate;
        std::function<bool(const PipelineRequest &)> fail_if;
        std::shared_ptr<PipelineService> service;

        explicit ServiceRig(std::shared_ptr<PersistentCache> cache = nullptr, u32 concurrency = 4, std::shared_ptr<Gate> gate_in = nullptr) : gate(std::move(gate_in)) {
            PipelineServiceConfig config;
            config.max_concurrent_jobs = concurrency;
            config.cache = std::move(cache);
            config.compile = [this](const PipelineRequest &r, const Async::CancellationToken &) -> std::expected<CompiledShader, std::string> {
                if (gate) gate->wait();
                ++compiles;
                {
                    std::lock_guard lock(m);
                    compile_order.push_back(r.identity.label);
                }
                if (fail_if && fail_if(r)) return std::unexpected(std::string("syntax error in " + r.identity.label));
                CompiledShader out;
                out.bytes = {std::byte{1}, std::byte{2}, std::byte{3}};
                return out;
            };
            config.create = [this](const PipelineRequest &r, const CompiledShader &, const Async::CancellationToken &) -> std::expected<std::shared_ptr<const void>, std::string> {
                ++creates;
                return std::shared_ptr<const void>(std::make_shared<std::string>(r.identity.label));
            };
            service = std::make_shared<PipelineService>(std::move(config));
        }
        static PipelineRequest req(std::string label, std::string logical = {}, u64 source = 1, Priority priority = Priority::Visible, std::string owner = {}) {
            PipelineRequest r;
            r.identity.label = std::move(label);
            r.identity.logical_name = logical.empty() ? r.identity.label : std::move(logical);
            r.identity.source_hash = source;
            r.priority = priority;
            r.owner = std::move(owner);
            return r;
        }
    };

    void pipeline_service() {
        {
            ServiceRig rig;
            const PipelineTicket t1 = rig.service->request(ServiceRig::req("lighting"));
            const PipelineTicket t2 = rig.service->request(ServiceRig::req("lighting"));
            check(t1.key == t2.key, "identical requests have the same key");
            t1.done.wait();
            check(rig.service->state(t1.key) == TicketState::Ready && rig.service->is_ready(t1.key) && rig.service->get(t1.key) != nullptr, "a request becomes ready");
            check(rig.compiles == 1 && rig.creates == 1 && rig.service->stats().deduplicated >= 1, "identical requests share one compile");
            check(*static_cast<const std::string *>(rig.service->get(t1.key).get()) == "lighting", "the created pipeline is handed back");

            // Every identity input makes a different key.
            PipelineRequest base = ServiceRig::req("v");
            const u64 k0 = base.identity.key_hash();
            auto differs = [&](auto edit) {
                PipelineRequest r = base;
                edit(r.identity);
                return r.identity.key_hash() != k0;
            };
            check(differs([](PipelineIdentity &i) { i.source_hash = 99; }) && differs([](PipelineIdentity &i) { i.compiler_version = 2; }) && differs([](PipelineIdentity &i) { i.language_version = 2; }) &&
                      differs([](PipelineIdentity &i) { i.options_hash = 5; }) && differs([](PipelineIdentity &i) { i.specialization_hash = 5; }) && differs([](PipelineIdentity &i) { i.layout_hash = 5; }) &&
                      differs([](PipelineIdentity &i) { i.target_formats_hash = 5; }) && differs([](PipelineIdentity &i) { i.sample_count = 4; }) && differs([](PipelineIdentity &i) { i.state_hash = 5; }) &&
                      differs([](PipelineIdentity &i) { i.backend_id = 5; }) && differs([](PipelineIdentity &i) { i.device_id = 5; }),
                  "source, compiler, language, options, specialization, layout, formats, samples, state, backend and device all change the key");

            // A changed source is a new pipeline; the old one stays available as the previous variant.
            const PipelineTicket v1 = rig.service->request(ServiceRig::req("mat", "material", 1));
            v1.done.wait();
            const PipelineTicket v2 = rig.service->request(ServiceRig::req("mat", "material", 2));
            check(!(v1.key == v2.key), "an edited shader gets a new key");
            check(rig.service->previous("material") && *rig.service->previous("material") == v1.key, "the last ready variant is remembered before the new one finishes or as it finishes");
            v2.done.wait();
            check(*rig.service->previous("material") == v2.key, "the previous-variant record follows the newest ready variant");
        }
        {
            // Failure is reported, retained, and retryable.
            ServiceRig rig;
            rig.fail_if = [](const PipelineRequest &r) { return r.identity.label == "broken"; };
            const PipelineTicket t = rig.service->request(ServiceRig::req("broken"));
            t.done.wait();
            check(rig.service->state(t.key) == TicketState::Failed && rig.service->error(t.key).find("syntax error") != std::string::npos, "a failed compile is retained with its message");
            const int before = rig.compiles;
            (void)rig.service->request(ServiceRig::req("broken"));
            rig.service->wait_idle();
            check(rig.compiles == before, "a known failure is not recompiled on every request");
            rig.fail_if = nullptr;
            PipelineRequest retry = ServiceRig::req("broken");
            retry.retry_failed = true;
            const PipelineTicket again = rig.service->request(retry);
            again.done.wait();
            check(rig.service->state(again.key) == TicketState::Ready, "retry_failed retries after the source was fixed");
        }
        {
            // Priorities and cancellation with one worker, blocked on a gate.
            auto gate = std::make_shared<Gate>();
            ServiceRig rig(nullptr, 1, gate);
            const PipelineTicket first = rig.service->request(ServiceRig::req("first", {}, 1, Priority::Visible));
            wait_until([&] { return rig.service->state(first.key) == TicketState::Compiling; });
            const PipelineTicket low = rig.service->request(ServiceRig::req("low", {}, 1, Priority::Background, "level2"));
            const PipelineTicket mid = rig.service->request(ServiceRig::req("mid", {}, 1, Priority::Visible, "level2"));
            const PipelineTicket high = rig.service->request(ServiceRig::req("high", {}, 1, Priority::Immediate));
            const PipelineTicket drop = rig.service->request(ServiceRig::req("drop", {}, 1, Priority::Visible, "level1"));
            check(rig.service->cancel(drop.key) && rig.service->state(drop.key) == TicketState::Cancelled, "a queued request can be cancelled");
            check(rig.service->cancel_owner("level2") == 2, "cancel_owner drops everything a level requested");
            check(rig.service->state(low.key) == TicketState::Cancelled && rig.service->state(mid.key) == TicketState::Cancelled, "owned requests are cancelled");
            gate->release();
            high.done.wait();
            first.done.wait();
            rig.service->wait_idle();
            check(rig.compile_order == std::vector<std::string>({"first", "high"}), "cancelled requests never compile and the rest run by priority");
            check(rig.service->stats().cancelled == 3, "cancellations are counted");
        }
        {
            // Persistent cache: a second service compiles nothing.
            const std::filesystem::path dir = std::filesystem::temp_directory_path() / "sturdy_graph_pipeline_cache_test";
            std::filesystem::remove_all(dir);
            {
                ServiceRig rig(std::make_shared<DirectoryPersistentCache>(dir));
                rig.service->request(ServiceRig::req("cached")).done.wait();
                check(rig.compiles == 1, "first run compiles");
            }
            {
                ServiceRig rig(std::make_shared<DirectoryPersistentCache>(dir));
                const PipelineTicket t = rig.service->request(ServiceRig::req("cached"));
                t.done.wait();
                check(rig.compiles == 0 && rig.creates == 1 && rig.service->stats().cache_hits == 1 && rig.service->is_ready(t.key), "a persistent cache hit skips compilation");
            }
            {
                // A corrupt file is a miss, not a crash.
                for (const auto &entry : std::filesystem::directory_iterator(dir)) {
                    std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "garbage";
                }
                ServiceRig rig(std::make_shared<DirectoryPersistentCache>(dir));
                rig.service->request(ServiceRig::req("cached")).done.wait();
                check(rig.compiles == 1, "a corrupt cache entry is ignored");
            }
            std::filesystem::remove_all(dir);
        }
        {
            // Batches: precompile a level's worth and watch progress.
            auto gate = std::make_shared<Gate>();
            ServiceRig rig(nullptr, 2, gate);
            std::vector<PipelineRequest> requests;
            for (int i = 0; i < 6; ++i) requests.push_back(ServiceRig::req("shader" + std::to_string(i)));
            requests.push_back(ServiceRig::req("shader0")); // duplicate inside the batch
            const PipelineBatch batch = rig.service->precompile(requests);
            check(batch.total() == 7 && !batch.done() && batch.progress() < 1.0f, "a batch reports its size and progress");
            gate->release();
            batch.completion().wait();
            check(batch.done() && batch.finished() == 7 && batch.failed() == 0 && rig.compiles == 6, "awaiting a batch waits for all of it; duplicates compile once");
            const PipelineBatch empty = rig.service->precompile({});
            check(empty.done() && empty.completion().is_done(), "an empty batch is done");
            const PipelineBatch again = rig.service->precompile(std::span<const PipelineRequest>(requests.data(), 2));
            again.completion().wait();
            check(again.done() && rig.compiles == 6, "precompiling what is already ready finishes at once");
        }
    }

    void missing_shader_policies() {
        auto gate = std::make_shared<Gate>();
        Rig rig;
        ServiceRig services(nullptr, 2, gate);
        rig.pipelines = services.service;
        rig.backend->auto_complete = true;
        // Each policy gets a node that needs "fx" (not ready), feeding a mandatory consumer and an optional consumer.
        struct Case { const char *name; MissingShaderPolicy policy; };
        const Case cases[] = {{"skip", MissingShaderPolicy::Skip}, {"preserve", MissingShaderPolicy::PreserveOutput}, {"clear", MissingShaderPolicy::ClearOutput}, {"defer", MissingShaderPolicy::Defer}};
        for (const Case &c : cases) {
            const std::string n = c.name;
            const NodeId src = rig.add(n + "_src", {{"has_in", false}});
            const NodeId fx = rig.add(n + "_fx", {{"needs", std::string("fx")}, {"policy", static_cast<i64>(c.policy)}});
            const NodeId must = rig.add(n + "_must", {{"effect", true}, {"has_out", false}});
            const NodeId may = rig.add(n + "_may", {{"effect", true}, {"has_out", false}, {"optional_in", true}});
            rig.link(src, fx);
            rig.link(fx, must);
            rig.link(fx, may);
        }
        // Fallback and previous-variant cases.
        const NodeId fsrc = rig.add("fb_src", {{"has_in", false}});
        const NodeId ffx = rig.add("fb_fx", {{"needs", std::string("fx2")}, {"fallback", std::string("fx2_simple")}, {"policy", static_cast<i64>(MissingShaderPolicy::UseFallback)}, {"effect", true}, {"has_out", false}});
        rig.link(fsrc, ffx);
        const NodeId psrc = rig.add("prev_src", {{"has_in", false}});
        const NodeId pfx = rig.add("prev_fx", {{"needs", std::string("lit")}, {"policy", static_cast<i64>(MissingShaderPolicy::UsePrevious)}, {"effect", true}, {"has_out", false}});
        rig.link(psrc, pfx);
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched);

        // Nothing compiled yet; the render path must not block. Requests are in flight behind the gate.
        (void)services.service->request(ServiceRig::req("fx"));
        (void)services.service->request(ServiceRig::req("fx2_simple"));
        ExecutionHandle h = sched->flush();
        check(h.wait(ExecutionStage::GpuComplete, 2000ms) && h.result().outcome == ExecutionOutcome::Complete, "rendering continues while shaders are compiling");
        check(!rig.log->ran("skip_fx") && !rig.log->ran("skip_must") && rig.log->ran("skip_may(no in)"), "Skip: the node is skipped, a mandatory consumer too, an optional one runs without the input");
        check(!rig.log->ran("preserve_fx") && rig.log->ran("preserve_must") && rig.log->ran("preserve_may"), "PreserveOutput: the node is skipped but consumers run on the kept output");
        check(!rig.log->ran("clear_fx") && rig.log->ran("clear_must"), "ClearOutput: the node is skipped but consumers run on cleared output");
        check(!rig.log->ran("defer_fx") && !rig.log->ran("defer_must"), "Defer: the node is left out and so are its mandatory consumers");
        check(!rig.log->ran("fb_fx[fx2]") && !rig.log->ran("fb_fx[fx2_simple]") && !rig.log->ran("prev_fx[lit]"), "fallback and previous policies skip when neither exists yet");
        const std::shared_ptr<const GraphSnapshot> plan_while_waiting = h.snapshot();

        // The fallback becomes ready first: the node runs with it.
        gate->release();
        services.service->wait_idle();
        rig.log->clear();
        h = sched->flush();
        check(h.wait(ExecutionStage::GpuComplete), "second execution");
        check(rig.log->ran("skip_fx[fx]") && rig.log->ran("skip_must"), "once the shader is ready the node and its consumers run");
        check(rig.log->ran("fb_fx[fx2]") == false && rig.log->ran("fb_fx[fx2_simple]"), "UseFallback runs the node with its fallback pipeline while the original is missing");
        check(h.snapshot()->plan_hash() == plan_while_waiting->plan_hash() && h.snapshot()->stats().unchanged, "the readiness change did not recompile the graph");

        // UsePrevious: an older variant of the logical shader is ready, the current one is not.
        // An older build of the same logical shader (different source hash, so a different key from the one the node needs).
        services.service->request(ServiceRig::req("lit_v1", "lit", 0)).done.wait();
        check(services.service->previous("lit").has_value(), "a ready variant is known for the logical shader");
        rig.log->clear();
        h = sched->flush();
        const bool finished_ok = h.wait(ExecutionStage::GpuComplete);
        if (!rig.log->ran("prev_fx[lit_v1]")) {
            for (const std::string &e : rig.log->snapshot()) std::cerr << "  ran: " << e << '\n';
            for (const Diagnostic &d : h.result().diagnostics) std::cerr << "  diag: " << d.code << ' ' << d.node << ' ' << d.message << '\n';
        }
        check(finished_ok && rig.log->ran("prev_fx[lit_v1]"), "UsePrevious runs the node with the last ready variant of the same shader");
    }

    // ---- concurrency -----------------------------------------------------------------------------------------------------------------

    void concurrent_contribution() {
        Rig rig;
        rig.backend->auto_complete = true;
        std::unique_ptr<GraphScheduler> sched;
        rig.make_scheduler(sched, 3);
        constexpr int writers = 6;
        constexpr int per_writer = 40;
        std::atomic<bool> stop{false};
        std::atomic<int> committed_errors{0};
        std::vector<std::thread> threads;
        // Several systems (scene, UI, particles, ...) record chains of nodes and commit them with a single short lock each, while a driver flushes.
        for (int w = 0; w < writers; ++w) {
            threads.emplace_back([&, w] {
                for (int i = 0; i < per_writer; ++i) {
                    GraphRecorder rec = rig.graph->record();
                    const std::string base = "sys" + std::to_string(w) + "_" + std::to_string(i);
                    const NodeRef a = rec.add_node("work", base + "_a", PropertyBag{{"has_in", false}});
                    const NodeRef b = rec.add_node("work", base + "_b", PropertyBag{{"effect", true}, {"has_out", false}});
                    rec.connect(a, "out", b, "in");
                    rec.set_one_shot(a);
                    rec.set_one_shot(b);
                    rec.set_metadata(a, "system", std::to_string(w));
                    const CommitResult r = rec.commit();
                    committed_errors += static_cast<int>(r.errors.size());
                }
            });
        }
        std::thread driver([&] {
            u64 frame = 0;
            while (!stop.load()) {
                (void)sched->frame_boundary(frame++);
                std::this_thread::sleep_for(200us);
            }
        });
        for (std::thread &t : threads) t.join();
        stop = true;
        driver.join();
        // Drain what is left.
        for (int i = 0; i < 4; ++i) (void)sched->flush();
        sched->wait_idle();
        const auto ran = rig.log->snapshot();
        usize a_count = 0, b_count = 0;
        for (const std::string &e : ran) {
            a_count += e.ends_with("_a") ? 1 : 0;
            b_count += e.ends_with("_b") ? 1 : 0;
        }
        check(committed_errors == 0, "concurrent recorders commit without conflicts");
        check(a_count == b_count && a_count == static_cast<usize>(writers * per_writer), "every contributed node ran exactly once even though contributors and flushes raced");
        check(sched->stats().failed == 0, "no execution failed under concurrency");
    }

} // namespace

int main() {
    SFT::Async::Scheduler::initialize(4);
    stages_and_fire_and_forget();
    cancellation_and_limits();
    failures_and_policies();
    one_shot_and_roots();
    deferred_release_and_immutability();
    pipeline_service();
    missing_shader_policies();
    concurrent_contribution();
    SFT::Async::Scheduler::shutdown();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "GraphSchedulerTest: ok\n";
    return 0;
}
