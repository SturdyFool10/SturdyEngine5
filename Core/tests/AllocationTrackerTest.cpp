// The registry every GPU allocation enters: leases keep exact counts, a swept allocation is freed once by the tracker and never again by its
// owner, and a lease may outlive the tracker. No GPU needed.

#include <RHI/AllocationTracker.hpp>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

#undef assert
#define assert(condition)               \
    ((condition) ? static_cast<void>(0) \
                 : (std::fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition), std::abort()))

using namespace SFT;
using RHI::AllocationKind;
using RHI::AllocationTracker;

namespace {
    void counts_follow_the_leases() {
        AllocationTracker tracker;
        {
            auto buffer = tracker.track(AllocationKind::Buffer, 1000, true);
            auto texture = tracker.track(AllocationKind::Texture, 4000, true, "albedo");
            assert(tracker.live_count() == 2);
            const RHI::MemoryReport report = tracker.report();
            assert(report.live_bytes == 5000 && report.live_count == 2);
            assert(report.by_kind[static_cast<usize>(AllocationKind::Buffer)].live_bytes == 1000);
            assert(report.by_kind[static_cast<usize>(AllocationKind::Texture)].live_count == 1);
            assert(report.live.size() == 2 && report.live[1].label == "albedo");
            buffer.release();
            assert(tracker.live_count() == 1 && tracker.report().live_bytes == 4000);
            buffer.release(); // releasing twice changes nothing
            assert(tracker.live_count() == 1);
        } // the texture's lease ends with the scope
        const RHI::MemoryReport after = tracker.report();
        assert(after.live_count == 0 && after.live_bytes == 0);
        assert(after.peak_bytes == 5000);
        assert(after.by_kind[static_cast<usize>(AllocationKind::Buffer)].allocated_count == 1);
        assert(after.by_kind[static_cast<usize>(AllocationKind::Buffer)].freed_count == 1);
    }

    void a_moved_lease_registers_once() {
        AllocationTracker tracker;
        auto first = tracker.track(AllocationKind::Staging, 64, false);
        auto second = std::move(first);
        assert(!first.active() && second.active() && tracker.live_count() == 1);
        AllocationTracker::Lease third;
        third = std::move(second);
        assert(tracker.live_count() == 1);
        third.release();
        assert(tracker.live_count() == 0);
    }

    void sweep_frees_survivors_exactly_once() {
        AllocationTracker tracker;
        int reclaimed = 0;
        auto leaked = tracker.track(AllocationKind::Buffer, 256, true, "leaked", [&reclaimed] { ++reclaimed; });
        auto released = tracker.track(AllocationKind::Buffer, 512, true, {}, [&reclaimed] { reclaimed += 100; });
        released.release();
        assert(!leaked.swept());

        const auto freed = tracker.sweep();
        assert(freed.size() == 1 && freed[0].label == "leaked" && freed[0].size_bytes == 256);
        assert(reclaimed == 1); // the allocation that was released properly is not reclaimed again
        assert(leaked.swept());
        assert(tracker.live_count() == 0 && tracker.report().live_bytes == 0);
        assert(tracker.report().swept_count == 1);

        // The owner's late release is a no-op: no double count, no second reclaim.
        leaked.release();
        assert(reclaimed == 1 && tracker.report().by_kind[static_cast<usize>(AllocationKind::Buffer)].freed_count == 2);
        assert(tracker.sweep().empty());
    }

    void a_lease_may_outlive_its_tracker() {
        AllocationTracker::Lease lease;
        {
            AllocationTracker tracker;
            lease = tracker.track(AllocationKind::Texture, 8, true);
            assert(lease.active());
        }
        lease.release(); // must not touch freed state
        assert(!lease.active());
    }

    void imported_memory_is_not_counted_against_the_allocator() {
        AllocationTracker tracker;
        auto buffer = tracker.track(AllocationKind::Buffer, 100, true);
        auto imported = tracker.track(AllocationKind::Imported, 900, true);
        RHI::MemoryReport report = tracker.report();
        assert(report.live_bytes == 1000 && report.tracked_allocator_bytes == 100);
        report.allocator_bytes = 100;
        report.allocator_measured = true;
        assert(report.untracked_bytes() == 0);
        report.allocator_bytes = 612; // 512 bytes the allocator holds that nothing registered
        assert(report.untracked_bytes() == 512);
    }

    void applications_can_register_their_own_memory() {
        AllocationTracker tracker;
        // Nothing limits how much an application may register: the tracker only makes it visible.
        const u64 big = tracker.track_external(u64{1} << 40, true, "my own vkAllocateMemory");
        const u64 small = tracker.track_external(4096, false);
        assert(big != 0 && small != 0 && big != small);
        RHI::MemoryReport report = tracker.report();
        assert(report.live_count == 2 && report.by_kind[static_cast<usize>(AllocationKind::External)].live_bytes == (u64{1} << 40) + 4096);
        // External memory is the application's, not the allocator's, so it never counts as a hidden allocation.
        assert(report.tracked_allocator_bytes == 0);
        assert(tracker.release_external(big));
        assert(!tracker.release_external(big)); // already released
        assert(!tracker.release_external(123456));
        assert(tracker.live_count() == 1);
        // An external registration that is never released is reported by the sweep, but the tracker has nothing to free for it.
        const auto leaked = tracker.sweep();
        assert(leaked.size() == 1 && leaked[0].kind == AllocationKind::External);
        assert(tracker.live_count() == 0);
    }
} // namespace

int main() {
    counts_follow_the_leases();
    a_moved_lease_registers_once();
    sweep_frees_survivors_exactly_once();
    a_lease_may_outlive_its_tracker();
    imported_memory_is_not_counted_against_the_allocator();
    applications_can_register_their_own_memory();
    std::puts("AllocationTrackerTest passed");
    return 0;
}
