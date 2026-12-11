#pragma once

// The fire-and-forget front of the node render graph (plans/render-graph-v2.md section 6): systems edit a GraphDefinition (directly or through
// recorders) and never wait; the scheduler turns the current definition into an immutable snapshot, decides what runs, hands it to an
// ExecutionBackend and tells the caller about each stage through an ExecutionHandle. Nothing here blocks on the GPU unless the caller awaits it.

#include <Renderer/Graph/Execution.hpp>

#include <atomic>
#include <chrono>
#include <set>

namespace SFT::Renderer::Graph {

    /// What an execution has reached. Each stage is an independent awaitable on the handle.
    enum class ExecutionStage : u8 {
        /// The work was accepted (contributions recorded and merged); nothing else has happened.
        Accepted,
        /// The graph was compiled into a snapshot; diagnostics and the plan are available.
        Compiled,
        /// The command buffers were handed to the queues; the GPU may still be running them.
        Submitted,
        /// The GPU finished (and deferred releases ran).
        GpuComplete,
    };

    enum class ExecutionOutcome : u8 { Running, Complete, Failed, Cancelled };

    struct ExecutionResult {
        ExecutionOutcome outcome = ExecutionOutcome::Running;
        std::string message;
        std::vector<Diagnostic> diagnostics;
    };

    /// Where graph execution meets the GPU API. The default implementation lowers the snapshot onto the renderer's RenderGraph and RHI queues;
    /// tests use a fake. Every backend lowers the same snapshot with its own strategy (the plan's queue and sync data is advisory).
    class ExecutionBackend {
      public:
        struct Submission {
            std::shared_ptr<void> token;
        };
        struct SubmitContext {
            const GraphSnapshot &snapshot;
            RunSet &runs;
            u64 execution_index = 0;
            u64 frame_index = 0;
            /// Earlier executions this one must wait for on the GPU (`SubmitOptions::after`).
            std::vector<Submission> wait_on;
            /// Release callbacks that run once this execution's GPU work finished.
            std::function<void(std::function<void()>)> defer_until_complete;
            std::vector<Diagnostic> *diagnostics = nullptr;
            /// The scheduler's pipeline service, to hand to `RunEnvironment::service`.
            const PipelineService *service = nullptr;
        };

        virtual ~ExecutionBackend() = default;
        [[nodiscard]] virtual Capabilities capabilities() const = 0;
        /// Records and submits; returns once the work is handed to the queues (it must not wait for the GPU).
        [[nodiscard]] virtual std::expected<Submission, std::string> submit(SubmitContext &context) = 0;
        /// Calls `done` (from any thread) when the GPU finished the submission, or failed (device loss).
        virtual void on_complete(const Submission &submission, std::function<void(std::expected<void, std::string>)> done) = 0;
        virtual void device_lost() {}
    };

    struct ExecutionState;

    class ExecutionHandle {
      public:
        ExecutionHandle() = default;
        [[nodiscard]] bool valid() const noexcept { return state_ != nullptr; }
        [[nodiscard]] u64 id() const noexcept;

        [[nodiscard]] Async::TaskHandle<void> accepted() const;
        [[nodiscard]] Async::TaskHandle<void> compiled() const;
        [[nodiscard]] Async::TaskHandle<void> submitted() const;
        [[nodiscard]] Async::TaskHandle<void> gpu_complete() const;

        /// The highest stage reached so far.
        [[nodiscard]] ExecutionStage stage() const noexcept;
        [[nodiscard]] ExecutionResult result() const;
        [[nodiscard]] bool finished() const noexcept;
        /// The compiled plan (null until `compiled()` completes).
        [[nodiscard]] std::shared_ptr<const GraphSnapshot> snapshot() const;
        /// Cancels work that has not been submitted yet. True when it was cancelled; false once it was submitted (it cannot be recalled).
        bool cancel() const;
        /// Runs `fn` when the execution finished, failed or was cancelled (immediately if it already did).
        void on_finished(std::function<void(const ExecutionResult &)> fn) const;
        /// Blocks until the stage is reached. For tests and shutdown; the normal path never calls it.
        bool wait(ExecutionStage stage, std::chrono::milliseconds timeout = std::chrono::milliseconds(10000)) const;

      private:
        friend class GraphScheduler;
        explicit ExecutionHandle(std::shared_ptr<ExecutionState> state) : state_(std::move(state)) {}
        std::shared_ptr<ExecutionState> state_;
    };

    struct SubmitOptions {
        /// Executions this one must follow: it starts when they have been submitted, and the GPU waits for their completion signals.
        std::vector<ExecutionHandle> after;
        u64 frame_index = 0;
        std::string label;
    };

    struct SchedulerConfig {
        std::shared_ptr<ExecutionBackend> backend;
        /// Optional: lets nodes request pipelines (`prepare`) and applies `MissingShaderPolicy`.
        std::shared_ptr<PipelineService> pipelines;
        CompileOptions compile;
        /// How many executions may be between "started" and "GPU complete" at once; later ones queue without blocking the caller.
        u32 max_in_flight = 2;
        /// Where compile + submit run. Defaults to `Async::Scheduler` when running, otherwise the calling thread.
        std::function<void(std::function<void()>)> post;
    };

    struct SchedulerStats {
        u64 accepted = 0;
        u64 compiled = 0;
        u64 submitted = 0;
        u64 completed = 0;
        u64 failed = 0;
        u64 cancelled = 0;
        u32 in_flight = 0;
        u32 queued = 0;
    };

    class GraphScheduler {
      public:
        GraphScheduler(std::shared_ptr<GraphDefinition> definition, SchedulerConfig config);
        ~GraphScheduler();
        GraphScheduler(const GraphScheduler &) = delete;
        GraphScheduler &operator=(const GraphScheduler &) = delete;

        [[nodiscard]] const std::shared_ptr<GraphDefinition> &definition() const noexcept { return definition_; }

        /// Executes everything contributed so far. Returns immediately with a handle.
        ExecutionHandle flush(SubmitOptions options = {});
        /// Executes only the given nodes and what they need.
        ExecutionHandle flush_nodes(std::span<const NodeId> roots, SubmitOptions options = {});
        /// The automatic trigger: the renderer calls this when it has finished declaring a frame.
        ExecutionHandle frame_boundary(u64 frame_index);
        /// Executes an isolated graph (an off-screen render, a compute-only job) on its own, with its own handle.
        ExecutionHandle execute(std::shared_ptr<GraphDefinition> other, SubmitOptions options = {});

        /// Values for `TextureResource::size_source` (window size, render scale, shadow resolution). Changing one resizes tied resources at the
        /// next execution without touching the definition.
        void set_size(const std::string &name, RHI::Extent3D extent);
        /// Tells the scheduler the device was lost: cached plans and prepared state are dropped and the backend is told.
        void notify_device_lost();

        [[nodiscard]] std::shared_ptr<const GraphSnapshot> last_snapshot() const;
        [[nodiscard]] SchedulerStats stats() const;
        /// Blocks until nothing is queued or in flight (shutdown, tests).
        void wait_idle() const;

      private:
        struct Impl;
        ExecutionHandle submit_definition(std::shared_ptr<GraphDefinition> definition, std::vector<NodeId> roots, SubmitOptions options);
        void make_ready(const std::shared_ptr<ExecutionState> &state);
        void drain();
        void process(const std::shared_ptr<ExecutionState> &state);
        void finish(const std::shared_ptr<ExecutionState> &state, ExecutionOutcome outcome, std::string message, bool release_slot);

        std::shared_ptr<GraphDefinition> definition_;
        SchedulerConfig config_;
        std::unique_ptr<Impl> impl_;
    };

} // namespace SFT::Renderer::Graph
