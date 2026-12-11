#include <Renderer/Graph/Scheduler.hpp>

#include <deque>
#include <thread>
#include <unordered_map>

namespace SFT::Renderer::Graph {

    struct ExecutionState {
        u64 id = 0;
        std::shared_ptr<GraphDefinition> definition;
        std::vector<NodeId> roots;
        SubmitOptions options;
        Async::Promise<void> accepted, compiled, submitted, gpu_complete;
        /// 0 pending (cancellable), 1 past the point of no return (submitting or submitted), 2 cancelled.
        std::atomic<u8> phase{0};
        std::atomic<u8> stage{0};
        std::atomic<bool> finished{false};
        std::atomic<bool> holds_slot{false};
        struct Data {
            std::shared_ptr<const GraphSnapshot> snapshot;
            ExecutionResult result;
            std::vector<std::function<void(const ExecutionResult &)>> callbacks;
            std::vector<std::function<void()>> deferred;
            ExecutionBackend::Submission submission;
        };
        Async::Mutex<Data> data;
    };

    // ---- handle ----------------------------------------------------------------------------------------------------------------------

    u64 ExecutionHandle::id() const noexcept { return state_ ? state_->id : 0; }
    Async::TaskHandle<void> ExecutionHandle::accepted() const { return state_->accepted.handle(); }
    Async::TaskHandle<void> ExecutionHandle::compiled() const { return state_->compiled.handle(); }
    Async::TaskHandle<void> ExecutionHandle::submitted() const { return state_->submitted.handle(); }
    Async::TaskHandle<void> ExecutionHandle::gpu_complete() const { return state_->gpu_complete.handle(); }

    ExecutionStage ExecutionHandle::stage() const noexcept { return state_ ? static_cast<ExecutionStage>(state_->stage.load()) : ExecutionStage::Accepted; }
    bool ExecutionHandle::finished() const noexcept { return state_ == nullptr || state_->finished.load(); }

    ExecutionResult ExecutionHandle::result() const {
        if (!state_) return {};
        auto guard = state_->data.lock();
        return guard->result;
    }

    std::shared_ptr<const GraphSnapshot> ExecutionHandle::snapshot() const {
        if (!state_) return nullptr;
        auto guard = state_->data.lock();
        return guard->snapshot;
    }

    bool ExecutionHandle::cancel() const {
        if (!state_) return false;
        u8 expected = 0;
        return state_->phase.compare_exchange_strong(expected, 2);
    }

    void ExecutionHandle::on_finished(std::function<void(const ExecutionResult &)> fn) const {
        ExecutionResult now;
        {
            auto guard = state_->data.lock();
            if (!state_->finished.load()) {
                guard->callbacks.push_back(std::move(fn));
                return;
            }
            now = guard->result;
        }
        fn(now);
    }

    bool ExecutionHandle::wait(ExecutionStage target, std::chrono::milliseconds timeout) const {
        if (!state_) return true;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (state_->finished.load() || state_->stage.load() >= static_cast<u8>(target)) {
                // GpuComplete is only reached by finishing; the other stages are reached before.
                if (target != ExecutionStage::GpuComplete || state_->finished.load()) return true;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return false;
    }

    // ---- scheduler -------------------------------------------------------------------------------------------------------------------

    struct GraphScheduler::Impl {
        struct Queue {
            std::deque<std::shared_ptr<ExecutionState>> pending;
            u32 in_flight = 0;
            std::shared_ptr<const GraphSnapshot> last_main;
            std::unordered_map<const GraphDefinition *, std::shared_ptr<const GraphSnapshot>> last_other;
            std::set<std::pair<std::string, u64>> prepared;
            std::map<std::string, RHI::Extent3D> sizes;
        };
        Async::Mutex<Queue> queue;
        Async::Mutex<u8> compile_lock;
        std::atomic<u64> next_id{1};
        std::atomic<u64> accepted{0}, compiled{0}, submitted{0}, completed{0}, failed{0}, cancelled{0};
    };

    GraphScheduler::GraphScheduler(std::shared_ptr<GraphDefinition> definition, SchedulerConfig config)
        : definition_(std::move(definition)), config_(std::move(config)), impl_(std::make_unique<Impl>()) {
        if (!config_.post) {
            config_.post = [](std::function<void()> job) {
                if (Async::Scheduler::is_running()) (void)Async::Scheduler::spawn([job = std::move(job)]() { job(); });
                else job();
            };
        }
        config_.max_in_flight = std::max(1u, config_.max_in_flight);
    }

    GraphScheduler::~GraphScheduler() {
        // Let in-flight executions finish: their completion callbacks point at this object.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                auto guard = impl_->queue.lock();
                if (guard->in_flight == 0 && guard->pending.empty()) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void GraphScheduler::wait_idle() const {
        for (;;) {
            {
                auto guard = impl_->queue.lock();
                if (guard->in_flight == 0 && guard->pending.empty()) return;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

    void GraphScheduler::set_size(const std::string &name, RHI::Extent3D extent) {
        auto guard = impl_->queue.lock();
        guard->sizes[name] = extent;
    }

    void GraphScheduler::notify_device_lost() {
        {
            auto guard = impl_->queue.lock();
            guard->last_main.reset();
            guard->last_other.clear();
            guard->prepared.clear();
        }
        if (config_.backend) config_.backend->device_lost();
    }

    std::shared_ptr<const GraphSnapshot> GraphScheduler::last_snapshot() const {
        auto guard = impl_->queue.lock();
        return guard->last_main;
    }

    SchedulerStats GraphScheduler::stats() const {
        SchedulerStats s;
        s.accepted = impl_->accepted.load();
        s.compiled = impl_->compiled.load();
        s.submitted = impl_->submitted.load();
        s.completed = impl_->completed.load();
        s.failed = impl_->failed.load();
        s.cancelled = impl_->cancelled.load();
        auto guard = impl_->queue.lock();
        s.in_flight = guard->in_flight;
        s.queued = static_cast<u32>(guard->pending.size());
        return s;
    }

    ExecutionHandle GraphScheduler::flush(SubmitOptions options) { return submit_definition(definition_, {}, std::move(options)); }

    ExecutionHandle GraphScheduler::flush_nodes(std::span<const NodeId> roots, SubmitOptions options) {
        return submit_definition(definition_, std::vector<NodeId>(roots.begin(), roots.end()), std::move(options));
    }

    ExecutionHandle GraphScheduler::frame_boundary(u64 frame_index) {
        SubmitOptions options;
        options.frame_index = frame_index;
        options.label = "frame";
        return submit_definition(definition_, {}, std::move(options));
    }

    ExecutionHandle GraphScheduler::execute(std::shared_ptr<GraphDefinition> other, SubmitOptions options) { return submit_definition(std::move(other), {}, std::move(options)); }

    ExecutionHandle GraphScheduler::submit_definition(std::shared_ptr<GraphDefinition> definition, std::vector<NodeId> roots, SubmitOptions options) {
        auto state = std::make_shared<ExecutionState>();
        state->id = impl_->next_id.fetch_add(1);
        state->definition = std::move(definition);
        state->roots = std::move(roots);
        state->options = std::move(options);
        ++impl_->accepted;
        (void)state->accepted.set_value();
        ExecutionHandle handle(state);
        if (!config_.backend) {
            finish(state, ExecutionOutcome::Failed, "the scheduler has no backend", false);
            return handle;
        }
        if (state->options.after.empty()) {
            make_ready(state);
            return handle;
        }
        // Wait (without blocking anyone) until every predecessor has been submitted; a predecessor that never will fails this execution too.
        auto remaining = std::make_shared<std::atomic<usize>>(state->options.after.size());
        for (const ExecutionHandle &dependency : state->options.after) {
            dependency.submitted().on_done([this, state, remaining, dependency]() {
                if (static_cast<u8>(dependency.stage()) < static_cast<u8>(ExecutionStage::Submitted)) {
                    finish(state, ExecutionOutcome::Failed, "an execution it depends on was cancelled or failed before it was submitted", false);
                    return;
                }
                if (remaining->fetch_sub(1) == 1 && !state->finished.load()) make_ready(state);
            });
        }
        return handle;
    }

    void GraphScheduler::make_ready(const std::shared_ptr<ExecutionState> &state) {
        {
            auto guard = impl_->queue.lock();
            guard->pending.push_back(state);
        }
        drain();
    }

    void GraphScheduler::drain() {
        for (;;) {
            std::shared_ptr<ExecutionState> next;
            {
                auto guard = impl_->queue.lock();
                if (guard->in_flight >= config_.max_in_flight || guard->pending.empty()) return;
                next = std::move(guard->pending.front());
                guard->pending.pop_front();
                ++guard->in_flight;
            }
            next->holds_slot.store(true);
            config_.post([this, next]() { process(next); });
        }
    }

    void GraphScheduler::finish(const std::shared_ptr<ExecutionState> &state, ExecutionOutcome outcome, std::string message, bool release_slot) {
        std::vector<std::function<void()>> deferred;
        std::vector<std::function<void(const ExecutionResult &)>> callbacks;
        ExecutionResult result;
        {
            auto guard = state->data.lock();
            if (state->finished.load()) return;
            guard->result.outcome = outcome;
            if (!message.empty()) guard->result.message = std::move(message);
            deferred = std::move(guard->deferred);
            callbacks = std::move(guard->callbacks);
            result = guard->result;
            state->finished.store(true);
        }
        for (auto &fn : deferred) fn();
        switch (outcome) {
            case ExecutionOutcome::Complete: ++impl_->completed; break;
            case ExecutionOutcome::Failed: ++impl_->failed; break;
            case ExecutionOutcome::Cancelled: ++impl_->cancelled; break;
            case ExecutionOutcome::Running: break;
        }
        // Every awaitable completes whatever happened, so nobody waits forever; `stage` and `result` say how far it got.
        (void)state->compiled.set_value();
        (void)state->submitted.set_value();
        (void)state->gpu_complete.set_value();
        for (auto &callback : callbacks) callback(result);
        if (release_slot && state->holds_slot.exchange(false)) {
            {
                auto guard = impl_->queue.lock();
                if (guard->in_flight > 0) --guard->in_flight;
            }
            drain();
        }
    }

    void GraphScheduler::process(const std::shared_ptr<ExecutionState> &state) {
        // Compile, submit and one-shot removal are one critical section per scheduler: executions are submitted in the order they were compiled, and a
        // one-shot node can never be part of two plans. The lock is released before anything that can call back into the scheduler.
        std::optional<Async::MutexGuard<u8>> serial;
        serial.emplace(impl_->compile_lock.lock());
        const auto end = [&](ExecutionOutcome outcome, std::string message) {
            serial.reset();
            finish(state, outcome, std::move(message), true);
        };
        const auto fail = [&](std::string message) { end(ExecutionOutcome::Failed, std::move(message)); };
        const auto cancelled = [&]() { return state->phase.load() == 2; };
        if (cancelled()) return end(ExecutionOutcome::Cancelled, "cancelled before it started");

        // ---- compile (incremental against the previous snapshot of the same definition) ----
        std::shared_ptr<const GraphSnapshot> snapshot;
        {
            CompileOptions options = config_.compile;
            std::shared_ptr<const GraphSnapshot> previous;
            {
                auto guard = impl_->queue.lock();
                options.sizes = guard->sizes;
                if (state->definition == definition_) {
                    previous = guard->last_main;
                } else if (const auto it = guard->last_other.find(state->definition.get()); it != guard->last_other.end()) {
                    previous = it->second;
                }
            }
            options.capabilities = config_.backend->capabilities();
            options.only_roots = state->roots;
            snapshot = GraphCompiler::compile(*state->definition, options, previous);
            auto guard = impl_->queue.lock();
            if (state->definition == definition_) guard->last_main = snapshot;
            else guard->last_other[state->definition.get()] = snapshot;
        }
        ExecutionResult progress;
        for (const Diagnostic &d : snapshot->diagnostics()) progress.diagnostics.push_back(d);
        {
            auto guard = state->data.lock();
            guard->snapshot = snapshot;
            guard->result.diagnostics = progress.diagnostics;
        }
        state->stage.store(static_cast<u8>(ExecutionStage::Compiled));
        ++impl_->compiled;
        (void)state->compiled.set_value();
        if (cancelled()) return end(ExecutionOutcome::Cancelled, "cancelled after compilation");

        // ---- prepare: node types request pipelines and build CPU data off the render thread ----
        std::vector<std::pair<u32, std::string>> prepare_failures;
        for (const u32 n : snapshot->order()) {
            const PlannedNode &node = snapshot->nodes()[n];
            if (!node.node_type) continue;
            const std::pair<std::string, u64> id{node.path, node.key};
            {
                auto guard = impl_->queue.lock();
                if (guard->prepared.contains(id)) continue;
            }
            PrepareContext context{node.path, node.config.get(), config_.pipelines.get()};
            NodeResult result;
            try {
                result = node.node_type->prepare(context, *node.config);
            } catch (const std::exception &e) {
                result = std::unexpected(NodeError{NodeError::Code::Failed, std::string("exception: ") + e.what()});
            }
            if (!result) {
                prepare_failures.emplace_back(n, result.error().message);
                continue;
            }
            auto guard = impl_->queue.lock();
            guard->prepared.insert(id);
        }

        // ---- decide what runs (missing shaders, failed prepares) ----
        RunSet runs = RunSet::resolve(*snapshot, config_.pipelines.get());
        for (const auto &[n, message] : prepare_failures) {
            const PlannedNode &node = snapshot->nodes()[n];
            progress.diagnostics.push_back(Diagnostic{Severity::Error, "prepare-failed", node.path, {}, message});
            if (node.decl.failure == FailurePolicy::FailExecution) return fail("node '" + node.path + "' failed to prepare: " + message);
            runs.mark_failed(*snapshot, n, message, node.decl.failure == FailurePolicy::SkipNode);
        }

        // ---- submit ----
        u8 expected = 0;
        if (!state->phase.compare_exchange_strong(expected, 1)) return end(ExecutionOutcome::Cancelled, "cancelled before submission");
        if (snapshot->stats().scheduled == 0) {
            state->stage.store(static_cast<u8>(ExecutionStage::Submitted));
            (void)state->submitted.set_value();
            ++impl_->submitted;
            const bool had_errors = snapshot->has_errors();
            {
                auto guard = state->data.lock();
                guard->result.diagnostics = progress.diagnostics;
            }
            return end(ExecutionOutcome::Complete, had_errors ? "nothing could be scheduled (see diagnostics)" : "");
        }
        ExecutionBackend::SubmitContext submit{*snapshot, runs, state->id, state->options.frame_index, {}, {}, &progress.diagnostics, config_.pipelines.get()};
        for (const ExecutionHandle &dependency : state->options.after) {
            auto guard = dependency.state_->data.lock();
            if (guard->submission.token) submit.wait_on.push_back(guard->submission);
        }
        submit.defer_until_complete = [state](std::function<void()> fn) {
            {
                auto guard = state->data.lock();
                if (!state->finished.load()) {
                    guard->deferred.push_back(std::move(fn));
                    return;
                }
            }
            fn(); // the execution already finished: nothing left to wait for
        };
        std::expected<ExecutionBackend::Submission, std::string> submission = config_.backend->submit(submit);
        {
            auto guard = state->data.lock();
            guard->result.diagnostics = progress.diagnostics;
        }
        if (!submission) return fail(submission.error());
        {
            auto guard = state->data.lock();
            guard->submission = *submission;
        }
        state->stage.store(static_cast<u8>(ExecutionStage::Submitted));
        ++impl_->submitted;
        (void)state->submitted.set_value();
        (void)state->definition->remove_one_shot(snapshot->one_shot_sources());
        serial.reset();
        config_.backend->on_complete(*submission, [this, state](std::expected<void, std::string> done) {
            if (done) finish(state, ExecutionOutcome::Complete, {}, true);
            else finish(state, ExecutionOutcome::Failed, done.error(), true);
        });
    }

} // namespace SFT::Renderer::Graph
