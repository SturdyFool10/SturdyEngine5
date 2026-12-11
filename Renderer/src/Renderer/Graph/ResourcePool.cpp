#include <Renderer/Graph/ResourcePool.hpp>

#include <algorithm>

namespace SFT::Renderer::Graph {

    RenderTargetPool::RenderTargetPool(std::shared_ptr<ResourceAllocator> allocator, u32 idle_frames_before_free) : allocator_(std::move(allocator)), idle_frames_(idle_frames_before_free) {}

    void RenderTargetPool::account(State &s, const Entry &e, bool adding, bool in_use) {
        const auto apply = [&](PoolStats &st) {
            u64 &bytes = in_use ? st.in_use_bytes : st.free_bytes;
            u32 &count = in_use ? st.in_use : st.free;
            if (adding) {
                bytes += e.bytes;
                ++count;
            } else {
                bytes -= e.bytes;
                --count;
            }
        };
        apply(s.totals);
        apply(s.per_pool[e.pool]);
    }

    usize RenderTargetPool::free_unused_locked(State &s, const std::string *pool, u64 bytes_wanted) {
        // Oldest first.
        std::vector<u64> victims;
        for (const auto &[id, e] : s.entries) {
            if (!e.in_use && (pool == nullptr || e.pool == *pool)) victims.push_back(id);
        }
        std::ranges::sort(victims, [&](u64 a, u64 b) { return s.entries[a].last_used < s.entries[b].last_used; });
        usize freed = 0;
        u64 freed_bytes = 0;
        for (const u64 id : victims) {
            if (bytes_wanted != 0 && freed_bytes >= bytes_wanted) break;
            Entry &e = s.entries[id];
            account(s, e, false, false);
            ++s.totals.frees;
            ++s.per_pool[e.pool].frees;
            freed_bytes += e.bytes;
            allocator_->release(e.handle);
            s.entries.erase(id);
            ++freed;
        }
        return freed;
    }

    std::expected<RenderTargetPool::Lease, PoolError> RenderTargetPool::acquire_locked(State &s, const ResourceDesc &desc, const AcquireOptions &options) {
        if (desc.kind == ResourceKind::Value) return std::unexpected(PoolError{PoolError::Code::InvalidDescription, "a value resource has no memory to pool"});
        const u64 bytes = desc.estimated_bytes();
        const u64 want_hash = desc.hash();
        if (!options.never_recycle) {
            // Reuse the most recently used matching allocation (warm in cache, and the oldest ones age out).
            Entry *best = nullptr;
            for (auto &[id, e] : s.entries) {
                if (e.in_use || e.never_recycle || e.pool != options.pool || e.desc.hash() != want_hash) continue;
                if (best == nullptr || e.last_used > best->last_used) best = &e;
            }
            if (best != nullptr) {
                account(s, *best, false, false);
                best->in_use = true;
                best->keep_frames = options.keep_frames;
                best->desc = desc; // label / pool metadata of the new user
                account(s, *best, true, true);
                ++s.totals.reuses;
                ++s.per_pool[options.pool].reuses;
                return Lease{best->id, best->handle, desc};
            }
        }
        // Budget: pooled allocations of this pool go first.
        if (const auto it = s.budgets.find(options.pool); it != s.budgets.end() && it->second != 0) {
            const PoolStats &st = s.per_pool[options.pool];
            const u64 used = st.in_use_bytes + st.free_bytes;
            if (used + bytes > it->second) {
                const u64 over = used + bytes - it->second;
                (void)free_unused_locked(s, &options.pool, over);
                const PoolStats &after = s.per_pool[options.pool];
                if (after.in_use_bytes + after.free_bytes + bytes > it->second) {
                    return std::unexpected(PoolError{PoolError::Code::OverBudget, "pool '" + options.pool + "' would exceed its budget of " + std::to_string(it->second) + " bytes"});
                }
            }
        }
        auto allocated = allocator_->allocate(desc);
        if (!allocated) {
            // Memory pressure: give back everything pooled and try once more.
            (void)free_unused_locked(s, nullptr, 0);
            allocated = allocator_->allocate(desc);
            if (!allocated) return std::unexpected(PoolError{PoolError::Code::AllocationFailed, allocated.error()});
        }
        Entry e;
        e.id = s.next_id++;
        e.handle = *allocated;
        e.desc = desc;
        e.bytes = bytes;
        e.pool = options.pool;
        e.never_recycle = options.never_recycle;
        e.keep_frames = options.keep_frames;
        e.last_used = s.frame;
        e.in_use = true;
        account(s, e, true, true);
        ++s.totals.allocations;
        ++s.per_pool[e.pool].allocations;
        const Lease lease{e.id, e.handle, desc};
        s.entries.emplace(e.id, std::move(e));
        return lease;
    }

    std::expected<RenderTargetPool::Lease, PoolError> RenderTargetPool::acquire(const ResourceDesc &desc, const AcquireOptions &options) {
        auto guard = state_.lock();
        return acquire_locked(*guard, desc, options);
    }

    bool RenderTargetPool::release(const Lease &lease) {
        auto guard = state_.lock();
        State &s = *guard;
        const auto it = s.entries.find(lease.id);
        if (it == s.entries.end() || !it->second.in_use) return false;
        Entry &e = it->second;
        account(s, e, false, true);
        if (e.never_recycle) {
            ++s.totals.frees;
            ++s.per_pool[e.pool].frees;
            allocator_->release(e.handle);
            s.entries.erase(it);
            return true;
        }
        e.in_use = false;
        e.last_used = s.frame;
        account(s, e, true, false);
        return true;
    }

    std::expected<RenderTargetPool::Lease, PoolError> RenderTargetPool::resize(const Lease &lease, const ResourceDesc &desc) {
        auto guard = state_.lock();
        State &s = *guard;
        const auto it = s.entries.find(lease.id);
        if (it == s.entries.end() || !it->second.in_use) return std::unexpected(PoolError{PoolError::Code::UnknownLease, "the lease does not exist or was released"});
        Entry &e = it->second;
        if (allocator_->resize_in_place(e.handle, desc)) {
            account(s, e, false, true);
            e.desc = desc;
            e.bytes = desc.estimated_bytes();
            account(s, e, true, true);
            return Lease{e.id, e.handle, desc};
        }
        AcquireOptions options;
        options.pool = e.pool;
        options.never_recycle = e.never_recycle;
        options.keep_frames = e.keep_frames;
        // Return the old allocation first so a budgeted pool can recycle its memory for the new one.
        const Lease old = lease;
        account(s, e, false, true);
        if (e.never_recycle) {
            ++s.totals.frees;
            ++s.per_pool[e.pool].frees;
            allocator_->release(e.handle);
            s.entries.erase(it);
        } else {
            e.in_use = false;
            e.last_used = s.frame;
            account(s, e, true, false);
        }
        auto fresh = acquire_locked(s, desc, options);
        (void)old;
        return fresh;
    }

    void RenderTargetPool::begin_frame(u64 frame) {
        auto guard = state_.lock();
        State &s = *guard;
        s.frame = frame;
        std::vector<u64> expired;
        for (const auto &[id, e] : s.entries) {
            if (e.in_use) continue;
            const u64 keep = std::max<u64>(idle_frames_, e.keep_frames);
            if (frame > e.last_used + keep) expired.push_back(id);
        }
        for (const u64 id : expired) {
            Entry &e = s.entries[id];
            account(s, e, false, false);
            ++s.totals.frees;
            ++s.per_pool[e.pool].frees;
            allocator_->release(e.handle);
            s.entries.erase(id);
        }
    }

    usize RenderTargetPool::trim() {
        auto guard = state_.lock();
        return free_unused_locked(*guard, nullptr, 0);
    }

    void RenderTargetPool::set_budget(const std::string &pool, u64 bytes) {
        auto guard = state_.lock();
        if (bytes == 0) guard->budgets.erase(pool);
        else guard->budgets[pool] = bytes;
    }

    PoolStats RenderTargetPool::stats() const {
        auto guard = state_.lock();
        return guard->totals;
    }

    PoolStats RenderTargetPool::stats(const std::string &pool) const {
        auto guard = state_.lock();
        const auto it = guard->per_pool.find(pool);
        return it == guard->per_pool.end() ? PoolStats{} : it->second;
    }

    // ---- persistent resources --------------------------------------------------------------------------------------------------------

    void PersistentResources::import_resource(std::string name, u64 handle) { imports_[std::move(name)] = handle; }
    void PersistentResources::forget_import(const std::string &name) { imports_.erase(name); }

    usize PersistentResources::release_unused(RenderTargetPool &pool) {
        usize released = 0;
        for (auto it = persistent_.begin(); it != persistent_.end();) {
            if (it->second.touched) {
                it->second.touched = false;
                ++it;
                continue;
            }
            for (const auto &lease : it->second.ring) pool.release(lease);
            it = persistent_.erase(it);
            ++released;
        }
        return released;
    }

    // ---- binder ----------------------------------------------------------------------------------------------------------------------

    std::expected<ExecutionResources, PoolError> ResourceBinder::bind(const GraphSnapshot &snapshot, RenderTargetPool &pool, PersistentResources &persistent,
                                                                      const std::function<bool(const PlannedResource &)> &skip, bool use_alias_groups) {
        ExecutionResources out;
        const auto &resources = snapshot.resources();
        out.bindings.resize(resources.size());
        const auto fail = [&](PoolError error) -> std::expected<ExecutionResources, PoolError> {
            release(out, pool);
            return std::unexpected(std::move(error));
        };
        const auto skipped = [&](const PlannedResource &r) { return skip && skip(r); };
        // Alias groups share one allocation.
        std::vector<RenderTargetPool::Lease> group_leases(snapshot.alias_groups().size());
        for (const AliasGroup &group : snapshot.alias_groups()) {
            if (!use_alias_groups || skipped(resources[group.resources.front()])) continue;
            AcquireOptions options;
            options.pool = group.desc.pool;
            auto lease = pool.acquire(group.desc, options);
            if (!lease) return fail(lease.error());
            group_leases[group.index] = *lease;
            out.transient_leases.push_back(*lease);
        }
        for (const PlannedResource &r : resources) {
            ExecutionResources::Binding &binding = out.bindings[r.index];
            if (r.desc.kind == ResourceKind::Value || r.desc.late_bound || skipped(r)) continue;
            if (r.desc.lifetime == Lifetime::External && !r.exported) {
                // An import: the application owns it, looked up by name.
                const auto it = persistent.imports_.find(r.name);
                if (it == persistent.imports_.end()) return fail(PoolError{PoolError::Code::UnknownLease, "no imported resource named '" + r.name + "' was provided"});
                binding.handles = {it->second};
                binding.external = true;
                continue;
            }
            if (use_alias_groups && r.alias_group != ~0u) {
                binding.handles = {group_leases[r.alias_group].handle};
                continue;
            }
            if (r.desc.lifetime == Lifetime::Persistent || r.history_slots > 1) {
                auto &p = persistent.persistent_[r.name];
                const u32 slots = std::max(1u, r.history_slots);
                if (p.desc_hash != r.desc.hash() || p.ring.size() != slots) {
                    // New or changed: reallocate the ring (a resolution change recreates history, which temporal effects must expect).
                    for (const auto &lease : p.ring) pool.release(lease);
                    p.ring.clear();
                    p.head = 0;
                    p.desc_hash = r.desc.hash();
                    AcquireOptions options;
                    options.pool = r.desc.pool;
                    options.never_recycle = true;
                    for (u32 i = 0; i < slots; ++i) {
                        auto lease = pool.acquire(r.desc, options);
                        if (!lease) return fail(lease.error());
                        p.ring.push_back(*lease);
                    }
                } else if (slots > 1) {
                    p.head = (p.head + 1) % slots; // the oldest copy becomes this execution's output
                }
                p.touched = true;
                for (u32 age = 0; age < slots; ++age) binding.handles.push_back(p.ring[(p.head + slots - age) % slots].handle);
                continue;
            }
            AcquireOptions options;
            options.pool = r.desc.pool;
            options.never_recycle = r.exported; // an exported allocation leaves the pool for good
            auto lease = pool.acquire(r.desc, options);
            if (!lease) return fail(lease.error());
            binding.handles = {lease->handle};
            if (r.exported) out.exported[r.name] = *lease;
            else out.transient_leases.push_back(*lease);
        }
        return out;
    }

    void ResourceBinder::release(ExecutionResources &resources, RenderTargetPool &pool) {
        for (const auto &lease : resources.transient_leases) pool.release(lease);
        resources.transient_leases.clear();
    }

} // namespace SFT::Renderer::Graph
