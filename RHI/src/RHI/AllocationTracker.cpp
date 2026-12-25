#include <RHI/AllocationTracker.hpp>

#include <algorithm>

namespace SFT::RHI {

    const char *allocation_kind_name(AllocationKind kind) noexcept {
        switch (kind) {
        case AllocationKind::Buffer: return "buffer";
        case AllocationKind::Texture: return "texture";
        case AllocationKind::RenderTarget: return "render target";
        case AllocationKind::AccelerationStructure: return "acceleration structure";
        case AllocationKind::OpacityMicromap: return "opacity micromap";
        case AllocationKind::MemoryHeap: return "memory heap";
        case AllocationKind::Staging: return "staging";
        case AllocationKind::Imported: return "imported";
        case AllocationKind::External: return "external";
        case AllocationKind::Other: return "other";
        }
        return "unknown";
    }

    namespace {
        usize kind_index(AllocationKind kind) noexcept { return static_cast<usize>(kind); }
    } // namespace

    void AllocationTracker::Lease::release() noexcept {
        if (entry_ == nullptr || state_ == nullptr) {
            entry_.reset();
            state_.reset();
            return;
        }
        {
            std::lock_guard lock(state_->mutex);
            // A swept entry was already removed (and counted) by `sweep`.
            if (const auto found = state_->live.find(entry_->info.id); found != state_->live.end() && found->second == entry_) {
                AllocationKindTotals &totals = state_->by_kind[kind_index(entry_->info.kind)];
                totals.live_count -= 1;
                totals.live_bytes -= entry_->info.size_bytes;
                totals.freed_count += 1;
                state_->live_bytes -= entry_->info.size_bytes;
                state_->live.erase(found);
            }
        }
        entry_.reset();
        state_.reset();
    }

    AllocationTracker::Lease AllocationTracker::track(AllocationKind kind, u64 size_bytes, bool device_local, std::string label, Reclaim reclaim) {
        auto entry = std::make_shared<Entry>();
        entry->info.kind = kind;
        entry->info.size_bytes = size_bytes;
        entry->info.device_local = device_local;
        entry->info.label = std::move(label);
        entry->reclaim = std::move(reclaim);
        {
            std::lock_guard lock(state_->mutex);
            entry->info.id = state_->next_id++;
            state_->live.emplace(entry->info.id, entry);
            AllocationKindTotals &totals = state_->by_kind[kind_index(kind)];
            totals.live_count += 1;
            totals.live_bytes += size_bytes;
            totals.peak_bytes = std::max(totals.peak_bytes, totals.live_bytes);
            totals.allocated_count += 1;
            state_->live_bytes += size_bytes;
            state_->peak_bytes = std::max(state_->peak_bytes, state_->live_bytes);
        }
        return Lease(state_, std::move(entry));
    }

    u64 AllocationTracker::track_external(u64 size_bytes, bool device_local, std::string label) {
        Lease lease = track(AllocationKind::External, size_bytes, device_local, std::move(label));
        const u64 id = lease.id();
        std::lock_guard lock(externals_mutex_);
        externals_.emplace(id, std::move(lease));
        return id;
    }

    bool AllocationTracker::release_external(u64 id) noexcept {
        Lease lease;
        {
            std::lock_guard lock(externals_mutex_);
            const auto found = externals_.find(id);
            if (found == externals_.end()) {
                return false;
            }
            lease = std::move(found->second);
            externals_.erase(found);
        }
        lease.release();
        return true;
    }

    MemoryReport AllocationTracker::report() const {
        MemoryReport out;
        std::lock_guard lock(state_->mutex);
        out.live.reserve(state_->live.size());
        for (const auto &[id, entry] : state_->live) {
            out.live.push_back(entry->info);
            if (entry->info.kind != AllocationKind::Imported && entry->info.kind != AllocationKind::External) {
                out.tracked_allocator_bytes += entry->info.size_bytes;
            }
        }
        std::ranges::sort(out.live, {}, &TrackedAllocation::id);
        out.by_kind = state_->by_kind;
        out.live_bytes = state_->live_bytes;
        out.live_count = state_->live.size();
        out.peak_bytes = state_->peak_bytes;
        out.swept_count = state_->swept_count;
        return out;
    }

    u64 AllocationTracker::live_count() const {
        std::lock_guard lock(state_->mutex);
        return state_->live.size();
    }

    std::vector<TrackedAllocation> AllocationTracker::sweep() noexcept {
        std::vector<std::shared_ptr<Entry>> survivors;
        {
            std::lock_guard lock(state_->mutex);
            survivors.reserve(state_->live.size());
            for (auto &[id, entry] : state_->live) {
                survivors.push_back(entry);
            }
            std::ranges::sort(survivors, {}, [](const std::shared_ptr<Entry> &entry) { return entry->info.id; });
            // Counted and removed now, so a lease released afterwards finds nothing to do.
            for (const std::shared_ptr<Entry> &entry : survivors) {
                AllocationKindTotals &totals = state_->by_kind[kind_index(entry->info.kind)];
                totals.live_count -= 1;
                totals.live_bytes -= entry->info.size_bytes;
                totals.freed_count += 1;
                state_->live_bytes -= entry->info.size_bytes;
            }
            state_->swept_count += survivors.size();
            state_->live.clear();
        }
        std::vector<TrackedAllocation> freed;
        freed.reserve(survivors.size());
        for (const std::shared_ptr<Entry> &entry : survivors) {
            // Marked first: from here the owner's lease says `swept()`, and the owner leaves the memory alone.
            entry->swept.store(true, std::memory_order_release);
            if (entry->reclaim) {
                try {
                    entry->reclaim();
                } catch (...) {
                    // Freeing must not throw out of teardown; the entry stays reported as freed.
                }
            }
            freed.push_back(entry->info);
        }
        return freed;
    }

    LeakCheck::~LeakCheck() {
        const std::vector<TrackedAllocation> leaked = tracker_.sweep();
        for (const TrackedAllocation &allocation : leaked) {
            Foundation::log_error("{}: {} #{} of {} bytes was never released by its owner{}{}", owner_, allocation_kind_name(allocation.kind), allocation.id,
                                  allocation.size_bytes, allocation.label.empty() ? "" : ": ", allocation.label);
        }
    }

} // namespace SFT::RHI
