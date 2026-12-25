#pragma once

#include <Foundation/Types.hpp>
#include <Foundation/UString.hpp>

#include <functional>
#include <memory>
#include <vector>

namespace SFT::Foundation::Memory {

    /// One thread's stack, as the OS has it.
    ///
    /// `committed_bytes` is the number that costs RAM: the stack pages that are backed by physical memory. A stack's pages stay backed
    /// once touched, so this is also the thread's high-water mark. `reserved_bytes` is only address space.
    struct StackUsage {
        UString thread_name;
        /// Unique among the threads registered in this process; ids are never reused.
        u64 thread_id = 0;
        usize reserved_bytes = 0;
        usize committed_bytes = 0;
        /// How deep the stack is right now. Only the calling thread can read its own stack pointer, so this is `depth_valid` only for the
        /// entry that belongs to the thread that took the snapshot.
        usize depth_bytes = 0;
        bool depth_valid = false;
        /// False when the platform gave no bounds for this thread; the sizes are then zero rather than guessed.
        bool measured = false;
    };

    /// What the system allocator (`malloc`/`operator new`) holds. The engine's own `Memory::allocate` goes through mimalloc and is counted
    /// in `HeapUsage`; everything else, including this process's `new` and every library's `malloc`, lands here.
    struct SystemHeapUsage {
        /// Bytes handed out and not yet freed.
        usize in_use_bytes = 0;
        /// Bytes the allocator has taken from the OS and still holds, in use or not.
        usize committed_bytes = 0;
        /// False when this platform has no way to ask (the numbers are then zero).
        bool measured = false;
    };

    /// One named share of the heap, reported by whoever registered it (see `register_ram_account`).
    struct RamAccountUsage {
        UString name;
        usize bytes = 0;
    };

    /// A snapshot of the process's RAM: stacks plus heaps, with the remainder the OS reports shown rather than hidden.
    struct RamUsage {
        /// Memory held by mimalloc (the engine's `Memory::allocate` family).
        usize mimalloc_bytes = 0;
        SystemHeapUsage system_heap;
        /// Every registered thread's stack.
        std::vector<StackUsage> stacks;
        /// Threads the OS says the process has; 0 when it cannot be asked. More than `stacks.size()` means some threads are not registered
        /// and their stacks are missing from `stack_bytes()`.
        usize os_thread_count = 0;
        /// The process's resident set as the OS reports it (physical RAM backing everything: heaps, stacks, code, mapped files, drivers).
        usize resident_bytes = 0;
        /// Named shares of the heap, from `register_ram_account`.
        std::vector<RamAccountUsage> accounts;

        /// RAM held by heaps: mimalloc plus the system allocator.
        [[nodiscard]] usize heap_bytes() const noexcept { return mimalloc_bytes + system_heap.committed_bytes; }
        /// RAM backing registered thread stacks.
        [[nodiscard]] usize stack_bytes() const noexcept {
            usize total = 0;
            for (const StackUsage &stack : stacks) {
                total += stack.committed_bytes;
            }
            return total;
        }
        /// Stack plus heap: the figure the engine accounts for.
        [[nodiscard]] usize tracked_bytes() const noexcept { return heap_bytes() + stack_bytes(); }
        /// Resident memory that is neither heap nor registered stack: executable and library images, mapped files, driver and GPU-visible
        /// host memory, unregistered thread stacks. Zero when the OS reports less than the tracked total.
        [[nodiscard]] usize other_bytes() const noexcept {
            const usize tracked = tracked_bytes();
            return resident_bytes > tracked ? resident_bytes - tracked : 0;
        }
        /// Sum of the named accounts.
        [[nodiscard]] usize accounted_bytes() const noexcept {
            usize total = 0;
            for (const RamAccountUsage &account : accounts) {
                total += account.bytes;
            }
            return total;
        }
        /// Heap that no account claims.
        [[nodiscard]] usize unaccounted_heap_bytes() const noexcept {
            const usize heap = heap_bytes();
            const usize accounted = accounted_bytes();
            return heap > accounted ? heap - accounted : 0;
        }
        [[nodiscard]] usize unregistered_thread_count() const noexcept {
            return os_thread_count > stacks.size() ? os_thread_count - stacks.size() : 0;
        }
    };

    /// Registers the calling thread's stack so snapshots include it, and names it. Idempotent per thread (a second call renames); the entry is
    /// removed on its own when the thread exits. The process's main thread is registered at startup as "main".
    ///
    /// @note This function does not throw exceptions.
    void track_current_thread_stack(const ustr &name) noexcept;

    /// The calling thread's own stack, including its current depth. Works whether or not the thread is registered.
    ///
    /// @note This function does not throw exceptions.
    [[nodiscard]] StackUsage current_thread_stack() noexcept;

    /// Every registered thread's stack.
    [[nodiscard]] std::vector<StackUsage> thread_stacks();

    /// The system allocator's holdings (see `SystemHeapUsage`).
    ///
    /// @note This function does not throw exceptions.
    [[nodiscard]] SystemHeapUsage system_heap_usage() noexcept;

    /// A function that reports how many bytes a subsystem owns right now. It may be called from any thread, at any time; it must not
    /// register or release accounts.
    using RamMeasureFn = std::function<usize()>;

    /// The registration of one account. Move-only; destroying it removes the account, and waits for a measurement already running so the
    /// callback's captures cannot be used after the owner is gone.
    class RamAccountHandle {
      public:
        RamAccountHandle() = default;
        ~RamAccountHandle();
        RamAccountHandle(const RamAccountHandle &) = delete;
        RamAccountHandle &operator=(const RamAccountHandle &) = delete;
        RamAccountHandle(RamAccountHandle &&other) noexcept : entry_(std::move(other.entry_)) {}
        RamAccountHandle &operator=(RamAccountHandle &&other) noexcept;

        [[nodiscard]] bool active() const noexcept { return entry_ != nullptr; }
        void release() noexcept;

        struct Entry;

      private:
        friend RamAccountHandle register_ram_account(UString name, RamMeasureFn measure);
        explicit RamAccountHandle(std::shared_ptr<Entry> entry) noexcept : entry_(std::move(entry)) {}
        std::shared_ptr<Entry> entry_;
    };

    /// Names a share of the heap. `measure` is called by every `ram_usage()` snapshot. Pair it with `Reflection::footprint_of` to measure a
    /// reflected object: `register_ram_account("scene", [&] { return Reflection::footprint_of(scene).total(); })`.
    [[nodiscard]] RamAccountHandle register_ram_account(UString name, RamMeasureFn measure);

    /// Takes a snapshot of the process's RAM: heaps, registered stacks, OS resident set and named accounts.
    [[nodiscard]] RamUsage ram_usage();

    /// A multi-line report of `usage`, one line per stack and account.
    [[nodiscard]] UString format_ram_usage(const RamUsage &usage);

    /// Logs a snapshot at info level.
    void log_ram_usage(const char *tag = "ram") noexcept;

} // namespace SFT::Foundation::Memory
