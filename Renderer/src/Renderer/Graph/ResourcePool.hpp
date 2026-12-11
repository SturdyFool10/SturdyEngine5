#pragma once

// Pooled, reusable GPU resources for the node render graph (plans/render-graph-v2.md section 8): a pool that hands out allocations by description with
// application-controlled reuse and budgets, and a binder that turns a snapshot's resource table into allocations (sharing one allocation per alias
// group, keeping persistent and history resources across executions, honouring imports and exports). The allocator is an interface, so all of this is
// testable without a device; the engine's allocator creates RHI textures and buffers.

#include <Renderer/Graph/Compiler.hpp>

#include <expected>
#include <unordered_map>

namespace SFT::Renderer::Graph {

    struct PoolError {
        enum class Code : u8 { OverBudget, AllocationFailed, UnknownLease, InvalidDescription };
        Code code = Code::AllocationFailed;
        std::string message;
    };

    /// Creates and destroys the actual GPU objects. `handle` is whatever the backend uses to name one (an RHI texture/buffer handle value).
    class ResourceAllocator {
      public:
        virtual ~ResourceAllocator() = default;
        [[nodiscard]] virtual std::expected<u64, std::string> allocate(const ResourceDesc &desc) = 0;
        virtual void release(u64 handle) = 0;
        /// Resizes `handle` to `to` without reallocating when the backend can (e.g. the new extent fits). Returns whether it did.
        [[nodiscard]] virtual bool resize_in_place(u64 handle, const ResourceDesc &to) {
            (void)handle;
            (void)to;
            return false;
        }
    };

    struct AcquireOptions {
        /// A named pool with its own budget and statistics; empty is the default pool.
        std::string pool;
        /// The resource is destroyed when released instead of being kept for reuse.
        bool never_recycle = false;
        /// A released allocation stays available for reuse at least this many frames before it may be freed (smooths resolution jitter).
        u32 keep_frames = 0;
    };

    struct PoolStats {
        u64 allocations = 0;
        u64 reuses = 0;
        u64 frees = 0;
        u64 in_use_bytes = 0;
        u64 free_bytes = 0;
        u32 in_use = 0;
        u32 free = 0;
    };

    class RenderTargetPool {
      public:
        struct Lease {
            u64 id = 0;
            u64 handle = 0;
            ResourceDesc desc;
            [[nodiscard]] explicit operator bool() const noexcept { return id != 0; }
        };

        explicit RenderTargetPool(std::shared_ptr<ResourceAllocator> allocator, u32 idle_frames_before_free = 3);

        [[nodiscard]] std::expected<Lease, PoolError> acquire(const ResourceDesc &desc, const AcquireOptions &options = {});
        /// Returns the allocation to the pool (or destroys it with `never_recycle`). The lease must not be used afterwards.
        bool release(const Lease &lease);
        /// A lease for a different size/format: the allocation is resized in place when the allocator can, otherwise swapped for a pooled or new one.
        [[nodiscard]] std::expected<Lease, PoolError> resize(const Lease &lease, const ResourceDesc &desc);

        /// Advances the frame clock and frees pooled allocations that have been idle longer than their keep time.
        void begin_frame(u64 frame);
        /// Frees every unused pooled allocation now (memory pressure, level change).
        usize trim();
        /// Limits the bytes (in use + pooled) of a pool; acquiring beyond it first frees pooled allocations, then fails with OverBudget. 0 removes the limit.
        void set_budget(const std::string &pool, u64 bytes);

        [[nodiscard]] PoolStats stats() const;
        [[nodiscard]] PoolStats stats(const std::string &pool) const;

      private:
        struct Entry {
            u64 id = 0;
            u64 handle = 0;
            ResourceDesc desc;
            u64 bytes = 0;
            std::string pool;
            bool never_recycle = false;
            u32 keep_frames = 0;
            u64 last_used = 0;
            bool in_use = false;
        };
        struct State {
            std::unordered_map<u64, Entry> entries;
            std::unordered_map<std::string, u64> budgets;
            u64 next_id = 1;
            u64 frame = 0;
            PoolStats totals;
            std::unordered_map<std::string, PoolStats> per_pool;
        };

        static void account(State &s, const Entry &e, bool adding, bool in_use);
        usize free_unused_locked(State &s, const std::string *pool, u64 bytes_wanted);
        [[nodiscard]] std::expected<Lease, PoolError> acquire_locked(State &s, const ResourceDesc &desc, const AcquireOptions &options);

        std::shared_ptr<ResourceAllocator> allocator_;
        u32 idle_frames_ = 3;
        mutable Async::Mutex<State> state_;
    };

    /// What an execution got for a snapshot's resources.
    struct ExecutionResources {
        /// Per snapshot resource: the allocation handles, `history_slots` of them for temporal resources (slot 0 is this execution's).
        struct Binding {
            std::vector<u64> handles;
            bool external = false;
        };
        std::vector<Binding> bindings;
        /// The leases this execution took that must go back to the pool when its GPU work completes.
        std::vector<RenderTargetPool::Lease> transient_leases;
        /// Exported resources by name: ownership passes to the application (the pool no longer tracks them).
        std::map<std::string, RenderTargetPool::Lease> exported;

        [[nodiscard]] u64 handle(u32 resource, u32 history_age = 0) const noexcept {
            if (resource >= bindings.size()) return 0;
            const Binding &b = bindings[resource];
            return history_age < b.handles.size() ? b.handles[history_age] : 0;
        }
    };

    /// Persistent and history resources that outlive one execution, keyed by name and description; also the table of resources the application
    /// imported (its own textures and buffers).
    class PersistentResources {
      public:
        /// Declares an application-owned resource under the name an `External`-lifetime output pin uses; the graph never frees it.
        void import_resource(std::string name, u64 handle);
        void forget_import(const std::string &name);
        /// Frees persistent resources that no recent snapshot used (a node was removed).
        usize release_unused(RenderTargetPool &pool);

      private:
        friend class ResourceBinder;
        struct Persistent {
            u64 desc_hash = 0;
            std::vector<RenderTargetPool::Lease> ring;
            u32 head = 0;
            bool touched = false;
        };
        std::map<std::string, Persistent> persistent_;
        std::map<std::string, u64> imports_;
    };

    class ResourceBinder {
      public:
        /// Allocates (or reuses) what `snapshot` needs: one allocation per alias group, own allocations for the rest, persistent and history
        /// resources from `persistent`, imports by name, and takes exported resources out of the pool.
        /// `skip` (optional) names resources the caller allocates itself (for example transient textures the RenderGraph aliases); they get no binding.
        [[nodiscard]] static std::expected<ExecutionResources, PoolError> bind(const GraphSnapshot &snapshot, RenderTargetPool &pool, PersistentResources &persistent,
                                                                               const std::function<bool(const PlannedResource &)> &skip = {}, bool use_alias_groups = true);
        /// Returns the execution's transient allocations to the pool (call when the GPU finished with them).
        static void release(ExecutionResources &resources, RenderTargetPool &pool);
    };

} // namespace SFT::Renderer::Graph
