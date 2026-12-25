#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#pragma endregion

namespace SFT::RHI {

    /// What a block of GPU memory is for. A report breaks live memory down by this; nothing else about an allocation is required.
    enum class AllocationKind : u8 {
        Buffer,
        Texture,
        /// A texture the renderer draws into every frame (colour/depth/storage targets).
        RenderTarget,
        AccelerationStructure,
        OpacityMicromap,
        /// A block of memory placed textures share.
        MemoryHeap,
        /// Host-visible memory that only carries data to the GPU.
        Staging,
        /// Memory the engine did not allocate through its allocator but frees (an imported external texture).
        Imported,
        /// Memory the application allocated itself, through the device's native handles or another API, and registered with
        /// `AllocationTracker::track_external`. The application frees it; the tracker only counts it.
        External,
        Other,
    };

    inline constexpr usize kAllocationKindCount = static_cast<usize>(AllocationKind::Other) + 1;

    [[nodiscard]] const char *allocation_kind_name(AllocationKind kind) noexcept;

    /// One live allocation, as a report lists it.
    struct TrackedAllocation {
        u64 id = 0;
        AllocationKind kind = AllocationKind::Other;
        u64 size_bytes = 0;
        /// In memory the GPU reads directly (VRAM on a discrete GPU) rather than host memory.
        bool device_local = false;
        /// Optional; empty when the creator gave none.
        std::string label;
    };

    /// Counters for one kind, kept since the tracker was made.
    struct AllocationKindTotals {
        u64 live_count = 0;
        u64 live_bytes = 0;
        u64 peak_bytes = 0;
        u64 allocated_count = 0;
        u64 freed_count = 0;
    };

    /// Everything live right now plus the counters, and what the backend's own allocator says it holds.
    struct MemoryReport {
        std::vector<TrackedAllocation> live;
        std::array<AllocationKindTotals, kAllocationKindCount> by_kind{};
        u64 live_bytes = 0;
        u64 live_count = 0;
        u64 peak_bytes = 0;
        /// Bytes the backend's allocator reports as allocated, from its own accounting and not from this tracker. Zero when the backend
        /// has no such accounting.
        u64 allocator_bytes = 0;
        /// True when `allocator_bytes` was measured, so `untracked_bytes` means something.
        bool allocator_measured = false;
        /// Allocations the tracker freed itself at teardown because their owners had not (see `AllocationTracker::sweep`).
        u64 swept_count = 0;

        /// Bytes the allocator holds that no tracked allocation accounts for: memory that was allocated without going through the tracker.
        /// Zero means no allocation is hidden; it is the number a leak or bypass shows up in.
        [[nodiscard]] i64 untracked_bytes() const noexcept {
            return allocator_measured ? static_cast<i64>(allocator_bytes) - static_cast<i64>(tracked_allocator_bytes) : 0;
        }

        /// The part of `live_bytes` that came from the backend's allocator (everything but `Imported` and `External`, which the tracker only observes).
        u64 tracked_allocator_bytes = 0;
    };

    /// The registry every GPU allocation of a device must enter, and the guarantee that none outlives the device.
    ///
    ///  - `track` registers an allocation and returns a [`Lease`]. The lease's owner is the resource; destroying the resource releases the
    ///    lease, so the registry is exactly the set of allocations that exist.
    ///  - A `Reclaim` can be given with an allocation: the code that frees it. If a resource is still alive when the device shuts down,
    ///    [`sweep`](AllocationTracker::sweep) runs it, so the memory is returned even though its owner leaked.
    ///  - A lease whose allocation was swept reports `swept()`, and its owner must not free it again.
    ///
    /// Thread-safe. The registry is shared by its leases, so a lease may outlive the tracker.
    class AllocationTracker {
      public:
        using Reclaim = std::function<void()>;

      private:
        struct Entry {
            TrackedAllocation info;
            Reclaim reclaim;
            std::atomic<bool> swept{false};
        };
        struct State {
            std::mutex mutex;
            std::unordered_map<u64, std::shared_ptr<Entry>> live;
            std::array<AllocationKindTotals, kAllocationKindCount> by_kind{};
            u64 live_bytes = 0;
            u64 peak_bytes = 0;
            u64 next_id = 1;
            u64 swept_count = 0;
        };

      public:
        /// The registration of one allocation. Move-only; releasing (or destroying) it removes the allocation from the registry.
        class Lease {
          public:
            Lease() = default;
            ~Lease() { release(); }
            Lease(const Lease &) = delete;
            Lease &operator=(const Lease &) = delete;
            Lease(Lease &&other) noexcept : state_(std::move(other.state_)), entry_(std::move(other.entry_)) {}
            Lease &operator=(Lease &&other) noexcept {
                if (this != &other) {
                    release();
                    state_ = std::move(other.state_);
                    entry_ = std::move(other.entry_);
                }
                return *this;
            }

            /// Whether this lease registers an allocation.
            [[nodiscard]] bool active() const noexcept { return entry_ != nullptr; }
            /// The allocation was freed by `AllocationTracker::sweep`: its owner must drop its handles without freeing them.
            [[nodiscard]] bool swept() const noexcept { return entry_ != nullptr && entry_->swept.load(std::memory_order_acquire); }
            [[nodiscard]] u64 id() const noexcept { return entry_ != nullptr ? entry_->info.id : 0; }

            /// Removes the allocation from the registry. Call it after the memory is freed.
            void release() noexcept;

          private:
            friend class AllocationTracker;
            Lease(std::shared_ptr<State> state, std::shared_ptr<Entry> entry) noexcept : state_(std::move(state)), entry_(std::move(entry)) {}
            std::shared_ptr<State> state_;
            std::shared_ptr<Entry> entry_;
        };

        AllocationTracker() : state_(std::make_shared<State>()) {}

        /// Registers an allocation of `size_bytes`. `reclaim` frees it; it is only ever run by `sweep`, and only if the lease is still
        /// active then.
        [[nodiscard]] Lease track(AllocationKind kind, u64 size_bytes, bool device_local, std::string label = {}, Reclaim reclaim = {});

        /// Registers memory the application allocated itself (a native `vkAllocateMemory`, an API outside the RHI) so it shows in the
        /// report beside the engine's own. Nothing limits what an application may allocate: this only makes it visible. The application
        /// frees the memory and then calls [`release_external`](AllocationTracker::release_external) with the returned id; the tracker never
        /// frees it. One still registered at shutdown is reported as a leak.
        [[nodiscard]] u64 track_external(u64 size_bytes, bool device_local, std::string label = {});

        /// Ends the registration made by `track_external`. Returns false for an id that is not registered.
        bool release_external(u64 id) noexcept;

        /// Every live allocation and the counters. `allocator_bytes` is left for the caller, who knows the backend's own number.
        [[nodiscard]] MemoryReport report() const;

        [[nodiscard]] u64 live_count() const;

        /// Frees everything still registered by running each allocation's `Reclaim`, and returns what it freed. Call it when the device
        /// shuts down, after its resources have been destroyed: anything it returns was a leak, and is no longer one.
        [[nodiscard]] std::vector<TrackedAllocation> sweep() noexcept;

      private:
        std::shared_ptr<State> state_;
        std::mutex externals_mutex_;
        std::unordered_map<u64, Lease> externals_;
    };

    /// Reports, and frees, what a tracker still lists once the members that held its leases are gone. Declare it right after the tracker and
    /// before those members: members are destroyed in reverse order, so by the time this runs every resource has released its lease, and
    /// anything left was never released by its owner.
    class LeakCheck {
      public:
        LeakCheck(AllocationTracker &tracker, std::string owner) : tracker_(tracker), owner_(std::move(owner)) {}
        ~LeakCheck();
        LeakCheck(const LeakCheck &) = delete;
        LeakCheck &operator=(const LeakCheck &) = delete;

      private:
        AllocationTracker &tracker_;
        std::string owner_;
    };

} // namespace SFT::RHI
