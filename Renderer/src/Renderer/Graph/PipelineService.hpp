#pragma once

// Asynchronous shader compilation and pipeline creation for the node render graph (plans/render-graph-v2.md section 7).
//
// A node asks for a pipeline by key and never waits for it: the request is deduplicated against every identical one, compiled and created on
// worker threads, cached (in memory and optionally on disk), and the graph decides per node what to do while it is not ready (`MissingShaderPolicy`).
// The actual compiler and pipeline creator are injected, so the service is backend neutral and testable without a GPU; the engine wires
// `Core::Slang::ShaderCompiler` and `RHI::create_*_pipeline` into it.

#include <Renderer/Graph/Types.hpp>

#include <Async/Async.hpp>

#include <atomic>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace SFT::Renderer::Graph {

    /// What the scheduler asks to decide whether a node can run this execution.
    class PipelineAvailability {
      public:
        virtual ~PipelineAvailability() = default;
        [[nodiscard]] virtual bool is_ready(const PipelineKey &key) const = 0;
        /// The most recent ready variant of the same logical shader (for `UsePrevious`).
        [[nodiscard]] virtual std::optional<PipelineKey> previous(std::string_view logical_name) const = 0;
    };

    enum class Priority : u8 { Background, Prefetch, Visible, Immediate };

    enum class TicketState : u8 {
        Pending,
        Compiling,
        Creating,
        Ready,
        Failed,
        Cancelled,
        /// No such request.
        Unknown,
    };

    /// Every input that decides whether two pipelines are interchangeable. Changing any of them makes a different key, so a pipeline is never
    /// reused for an incompatible configuration; the persistent cache is keyed (and namespaced by backend/device) the same way.
    struct PipelineIdentity {
        std::string label;
        /// The shader as the application names it ("lighting", "tonemap"); variants of one logical shader share it.
        std::string logical_name;
        u64 source_hash = 0;
        u64 compiler_version = 0;
        u64 language_version = 0;
        u64 options_hash = 0;
        u64 specialization_hash = 0;
        /// Hash of the resource layout (bind group layouts / reflection signature).
        u64 layout_hash = 0;
        /// Hash of the render target formats and depth/stencil format.
        u64 target_formats_hash = 0;
        u32 sample_count = 1;
        /// Hash of the fixed-function pipeline state (blend, depth, rasterizer, topology, vertex layout).
        u64 state_hash = 0;
        u64 backend_id = 0;
        /// GPU + driver: a pipeline cache from another device must not be reused.
        u64 device_id = 0;

        [[nodiscard]] u64 key_hash() const noexcept {
            u64 h = hash_string(logical_name);
            for (const u64 v : {source_hash, compiler_version, language_version, options_hash, specialization_hash, layout_hash, target_formats_hash,
                                static_cast<u64>(sample_count), state_hash, backend_id, device_id}) {
                h = hash_combine(h, v);
            }
            return h;
        }
        [[nodiscard]] PipelineKey key() const { return PipelineKey{key_hash(), label.empty() ? logical_name : label}; }
    };

    struct PipelineRequest {
        PipelineIdentity identity;
        /// The compiler's input (source, module path, entry points, ...); opaque to the service.
        std::shared_ptr<const void> payload;
        Priority priority = Priority::Visible;
        /// Cancellation group: `cancel_owner` drops everything an obsolete scene/level/material requested.
        std::string owner;
        /// Retry even when the same key failed before.
        bool retry_failed = false;
    };

    struct CompiledShader {
        std::vector<std::byte> bytes;
        std::shared_ptr<const void> reflection;
    };

    using CompileFn = std::function<std::expected<CompiledShader, std::string>(const PipelineRequest &, const Async::CancellationToken &)>;
    /// Creates the pipeline object from compiled code; the result is whatever the backend uses (a handle wrapper), type erased.
    using CreateFn = std::function<std::expected<std::shared_ptr<const void>, std::string>(const PipelineRequest &, const CompiledShader &, const Async::CancellationToken &)>;

    /// Persistent compiled-shader cache, keyed by `PipelineIdentity::key_hash`.
    class PersistentCache {
      public:
        virtual ~PersistentCache() = default;
        [[nodiscard]] virtual std::optional<std::vector<std::byte>> lookup(u64 key) = 0;
        virtual void store(u64 key, std::span<const std::byte> bytes) = 0;
    };

    /// One checksummed file per key in a directory; writes are atomic (temp file + rename).
    class DirectoryPersistentCache final : public PersistentCache {
      public:
        explicit DirectoryPersistentCache(std::filesystem::path directory, u32 format_version = 1);
        [[nodiscard]] std::optional<std::vector<std::byte>> lookup(u64 key) override;
        void store(u64 key, std::span<const std::byte> bytes) override;

      private:
        [[nodiscard]] std::filesystem::path file_for(u64 key) const;
        std::filesystem::path directory_;
        u32 format_version_ = 1;
    };

    struct PipelineServiceConfig {
        CompileFn compile;
        CreateFn create;
        /// Runs a job on a worker; defaults to `Async::Scheduler` when it is running and to the calling thread otherwise.
        std::function<void(std::function<void()>)> post;
        std::shared_ptr<PersistentCache> cache;
        /// How many compile/create jobs run at once (0: the number of scheduler workers, at least 1).
        u32 max_concurrent_jobs = 0;
    };

    struct PipelineTicket {
        PipelineKey key;
        /// Completes when the pipeline is ready, failed or was cancelled.
        Async::TaskHandle<void> done;
    };

    /// A group of requests (a scene's, a material's, a level's) you can watch and await together.
    class PipelineBatch {
      public:
        PipelineBatch() = default;
        [[nodiscard]] usize total() const noexcept { return state_ ? state_->total : 0; }
        [[nodiscard]] usize finished() const noexcept { return state_ ? state_->finished.load() : 0; }
        [[nodiscard]] usize failed() const noexcept { return state_ ? state_->failed.load() : 0; }
        [[nodiscard]] bool done() const noexcept { return state_ == nullptr || state_->finished.load() >= state_->total; }
        [[nodiscard]] f32 progress() const noexcept { return total() == 0 ? 1.0f : static_cast<f32>(finished()) / static_cast<f32>(total()); }
        [[nodiscard]] Async::TaskHandle<void> completion() const { return state_->completion.handle(); }

      private:
        friend class PipelineService;
        struct State {
            usize total = 0;
            std::atomic<usize> finished{0};
            std::atomic<usize> failed{0};
            Async::Promise<void> completion;
        };
        std::shared_ptr<State> state_;
    };

    struct PipelineServiceStats {
        u64 requested = 0;
        u64 deduplicated = 0;
        u64 compiled = 0;
        u64 cache_hits = 0;
        u64 created = 0;
        u64 failed = 0;
        u64 cancelled = 0;
        u32 running = 0;
        u32 queued = 0;
    };

    class PipelineService final : public PipelineAvailability {
      public:
        explicit PipelineService(PipelineServiceConfig config);
        ~PipelineService() override;
        PipelineService(const PipelineService &) = delete;
        PipelineService &operator=(const PipelineService &) = delete;

        /// Asks for a pipeline. Identical requests (same key) share one job and one result. Never blocks.
        PipelineTicket request(const PipelineRequest &request);
        /// Requests many at once and returns a handle to watch or await them as a group.
        PipelineBatch precompile(std::span<const PipelineRequest> requests);

        [[nodiscard]] TicketState state(const PipelineKey &key) const;
        [[nodiscard]] bool is_ready(const PipelineKey &key) const override { return state(key) == TicketState::Ready; }
        [[nodiscard]] std::optional<PipelineKey> previous(std::string_view logical_name) const override;
        /// The pipeline object once ready (null before).
        [[nodiscard]] std::shared_ptr<const void> get(const PipelineKey &key) const;
        /// Why a request failed ("" if it did not).
        [[nodiscard]] std::string error(const PipelineKey &key) const;

        /// Drops a request that has not started (a running one finishes but its result is discarded). Returns whether something was cancelled.
        bool cancel(const PipelineKey &key);
        /// Cancels every unfinished request made by `owner`; returns how many.
        usize cancel_owner(std::string_view owner);
        /// Forgets the previous-variant record of a logical shader (its source changed and the old variants should not be used as a fallback).
        void forget_logical(std::string_view logical_name);

        /// Blocks until nothing is queued or running (shutdown, tests).
        void wait_idle() const;
        [[nodiscard]] PipelineServiceStats stats() const;

      private:
        struct Entry;
        struct State;
        void pump();
        void run_job(const std::shared_ptr<Entry> &entry);
        void finish(const std::shared_ptr<Entry> &entry, TicketState result, std::string error, std::shared_ptr<const void> pipeline);

        PipelineServiceConfig config_;
        std::unique_ptr<State> state_;
    };

} // namespace SFT::Renderer::Graph
