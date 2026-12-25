/// C ABI for RAM accounting: `Foundation::Memory::ram_usage()` (stacks, heaps, the OS resident set) as snapshot handles, thread registration, and
/// named accounts whose measure callback is a C function pointer.
///
/// Thin: the measuring is `Foundation/RamUsage`. This layer keeps snapshots alive between calls (a foreign caller reads a snapshot piecemeal) and
/// turns a `(callback, user_data)` pair into the `std::function` an account wants.

#include <Foundation/Foundation.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace M = SFT::Foundation::Memory;

    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    struct RamState {
        std::mutex mutex;
        std::map<std::uint64_t, std::shared_ptr<const M::RamUsage>> snapshots;
        std::map<std::uint64_t, M::RamAccountHandle> accounts;
        std::uint64_t next_snapshot = 1;
        std::uint64_t next_account = 1;
    };

    /// Process-lifetime and never destroyed: a foreign thread may still call in while statics are torn down.
    [[nodiscard]] RamState &state() {
        static RamState *instance = new RamState();
        return *instance;
    }

    [[nodiscard]] std::shared_ptr<const M::RamUsage> find_snapshot(SturdyRamSnapshot snapshot) {
        RamState &ram = state();
        const std::scoped_lock lock{ram.mutex};
        const auto found = ram.snapshots.find(snapshot.id);
        return found == ram.snapshots.end() ? nullptr : found->second;
    }

    [[nodiscard]] SturdyRamStack convert(const M::StackUsage &stack) noexcept {
        SturdyRamStack out{};
        out.thread_id = stack.thread_id;
        out.reserved_bytes = stack.reserved_bytes;
        out.committed_bytes = stack.committed_bytes;
        out.depth_bytes = stack.depth_bytes;
        out.depth_valid = stack.depth_valid ? STURDY_TRUE : STURDY_FALSE;
        out.measured = stack.measured ? STURDY_TRUE : STURDY_FALSE;
        return out;
    }

    /// Writes a name out when the caller asked for one.
    [[nodiscard]] SturdyResult write_name(const SFT::Foundation::UString &name, char *buffer, std::size_t capacity, std::size_t *out_length) noexcept {
        if (buffer == nullptr && out_length == nullptr) {
            return STURDY_OK;
        }
        return copy_string_out(name.cpp_string_view(), buffer, capacity, out_length);
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_ram_track_current_thread(const char *name) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
        }
        M::track_current_thread_stack(name);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_current_stack(SturdyRamStack *out_stack, char *name, std::size_t capacity, std::size_t *out_name_length) {
    return guarded([&]() -> SturdyResult {
        if (out_stack == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        const M::StackUsage stack = M::current_thread_stack();
        *out_stack = convert(stack);
        return write_name(stack.thread_name, name, capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot(SturdyRamSnapshot *out_snapshot) {
    return guarded([&]() -> SturdyResult {
        if (out_snapshot == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        auto usage = std::make_shared<const M::RamUsage>(M::ram_usage());
        RamState &ram = state();
        const std::scoped_lock lock{ram.mutex};
        const std::uint64_t id = ram.next_snapshot++;
        ram.snapshots.emplace(id, std::move(usage));
        out_snapshot->id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_release(SturdyRamSnapshot snapshot) {
    return guarded([&]() -> SturdyResult {
        RamState &ram = state();
        const std::scoped_lock lock{ram.mutex};
        if (ram.snapshots.erase(snapshot.id) == 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such RAM snapshot (already released?)");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_summary(SturdyRamSnapshot snapshot, SturdyRamSummary *out_summary) {
    return guarded([&]() -> SturdyResult {
        const auto usage = find_snapshot(snapshot);
        if (usage == nullptr || out_summary == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown RAM snapshot, or a null output pointer");
        }
        std::uint64_t reserved = 0;
        for (const M::StackUsage &stack : usage->stacks) {
            reserved += stack.reserved_bytes;
        }
        SturdyRamSummary out{};
        out.mimalloc_bytes = usage->mimalloc_bytes;
        out.system_heap_in_use_bytes = usage->system_heap.in_use_bytes;
        out.system_heap_committed_bytes = usage->system_heap.committed_bytes;
        out.heap_bytes = usage->heap_bytes();
        out.stack_committed_bytes = usage->stack_bytes();
        out.stack_reserved_bytes = reserved;
        out.tracked_bytes = usage->tracked_bytes();
        out.resident_bytes = usage->resident_bytes;
        out.other_bytes = usage->other_bytes();
        out.accounted_bytes = usage->accounted_bytes();
        out.unaccounted_heap_bytes = usage->unaccounted_heap_bytes();
        out.os_thread_count = usage->os_thread_count;
        out.stack_count = static_cast<std::uint32_t>(usage->stacks.size());
        out.account_count = static_cast<std::uint32_t>(usage->accounts.size());
        out.system_heap_measured = usage->system_heap.measured ? STURDY_TRUE : STURDY_FALSE;
        *out_summary = out;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_stack(SturdyRamSnapshot snapshot, std::uint32_t index, SturdyRamStack *out_stack, char *name,
                                                       std::size_t capacity, std::size_t *out_name_length) {
    return guarded([&]() -> SturdyResult {
        const auto usage = find_snapshot(snapshot);
        if (usage == nullptr || out_stack == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown RAM snapshot, or a null output pointer");
        }
        if (index >= usage->stacks.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "stack index is past stack_count");
        }
        *out_stack = convert(usage->stacks[index]);
        return write_name(usage->stacks[index].thread_name, name, capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_account(SturdyRamSnapshot snapshot, std::uint32_t index, std::uint64_t *out_bytes, char *name,
                                                         std::size_t capacity, std::size_t *out_name_length) {
    return guarded([&]() -> SturdyResult {
        const auto usage = find_snapshot(snapshot);
        if (usage == nullptr || out_bytes == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown RAM snapshot, or a null output pointer");
        }
        if (index >= usage->accounts.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "account index is past account_count");
        }
        *out_bytes = usage->accounts[index].bytes;
        return write_name(usage->accounts[index].name, name, capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_report(char *buffer, std::size_t capacity, std::size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const SFT::Foundation::UString report = M::format_ram_usage(M::ram_usage());
        return copy_string_out(report.cpp_string_view(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_register_account(const char *name, SturdyRamMeasureCallback measure, void *user_data,
                                                         SturdyRamAccount *out_account) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || measure == nullptr || out_account == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name, callback and output pointer must not be null");
        }
        M::RamAccountHandle handle = M::register_ram_account(SFT::Foundation::UString{name}, [measure, user_data]() -> SFT::Foundation::usize {
            return static_cast<SFT::Foundation::usize>(measure(user_data));
        });
        RamState &ram = state();
        const std::scoped_lock lock{ram.mutex};
        const std::uint64_t id = ram.next_account++;
        ram.accounts.emplace(id, std::move(handle));
        out_account->id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_ram_unregister_account(SturdyRamAccount account) {
    return guarded([&]() -> SturdyResult {
        M::RamAccountHandle handle;
        {
            RamState &ram = state();
            const std::scoped_lock lock{ram.mutex};
            const auto found = ram.accounts.find(account.id);
            if (found == ram.accounts.end()) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such RAM account (already unregistered?)");
            }
            handle = std::move(found->second);
            ram.accounts.erase(found);
        }
        // Released outside the lock: it waits for a measurement in flight, and that callback may be calling back into this ABI.
        handle.release();
        return STURDY_OK;
    });
}

} // extern "C"
