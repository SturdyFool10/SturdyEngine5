// RAM accounting: heap (mimalloc plus the system allocator) and per-thread stacks, measured from the OS rather than estimated, plus the named
// accounts a subsystem registers. Each check allocates or touches a known amount and requires the snapshot to move by that much.

#include <Foundation/Foundation.hpp>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

namespace {
    using namespace SFT::Foundation;
    using namespace SFT::Foundation::Memory;

    int g_failures = 0;
    /// Keeps the compiler from proving an allocation unused and dropping it (a malloc/memset/free it can see through never allocates).
    void *volatile g_sink = nullptr;
    void check(bool condition, const char *message) {
        if (!condition) {
            log_error("FAILED: {}", message);
            ++g_failures;
        }
    }

    const StackUsage *find_stack(const RamUsage &usage, const char *name) {
        for (const StackUsage &stack : usage.stacks) {
            if (stack.thread_name.cpp_string() == name) {
                return &stack;
            }
        }
        return nullptr;
    }

    constexpr usize touched_stack_bytes = 512 * 1024;

    /// Touches one byte of every page of a 512 KiB frame (small enough for Windows' 1 MiB default thread stack) and reports the stack the
    /// thread has while that frame is live.
    [[gnu::noinline]] StackUsage touch_stack() {
        volatile char block[touched_stack_bytes];
        for (usize offset = 0; offset < sizeof(block); offset += 4096) {
            block[offset] = static_cast<char>(offset);
        }
        const StackUsage usage = current_thread_stack();
        block[0] = 1;
        return usage;
    }
} // namespace

int main() {
    const RamUsage baseline = ram_usage();
    check(baseline.resident_bytes > 0, "the OS reports a resident set");
    check(find_stack(baseline, "main") != nullptr, "the main thread's stack is registered at startup");
    check(baseline.tracked_bytes() == baseline.heap_bytes() + baseline.stack_bytes(), "tracked RAM is heap plus stack");

    // A thread's stack: bounds are the OS's, committed memory grows when pages are touched, depth is only valid on the calling thread.
    {
        const StackUsage self = current_thread_stack();
        check(self.measured && self.reserved_bytes >= 64 * 1024, "the calling thread's stack has measured bounds");
        check(self.depth_valid && self.depth_bytes < self.reserved_bytes, "the calling thread's depth lies inside its stack");
        check(self.committed_bytes > 0 && self.committed_bytes <= self.reserved_bytes, "some of the stack is committed, never more than reserved");
    }

    std::atomic<bool> release{false};
    std::atomic<bool> ready{false};
    std::atomic<usize> committed_after_touch{0};
    std::atomic<usize> committed_before_touch{0};
    std::thread worker([&] {
        track_current_thread_stack("ram-test-worker");
        committed_before_touch = current_thread_stack().committed_bytes;
        const StackUsage touched = touch_stack();
        committed_after_touch = touched.committed_bytes;
        ready = true;
        while (!release) {
            std::this_thread::yield();
        }
    });
    while (!ready) {
        std::this_thread::yield();
    }
    {
        const RamUsage usage = ram_usage();
        const StackUsage *stack = find_stack(usage, "ram-test-worker");
        check(stack != nullptr, "a thread that registered its stack is in the snapshot");
        if (stack != nullptr) {
            check(!stack->depth_valid, "another thread's depth cannot be read from here");
            check(stack->committed_bytes >= committed_before_touch + touched_stack_bytes - 64 * 1024, "touching a 512 KiB frame raises the thread's committed stack by about 512 KiB");
            check(stack->committed_bytes <= stack->reserved_bytes, "committed never exceeds reserved");
        }
        check(committed_after_touch >= committed_before_touch + touched_stack_bytes - 64 * 1024, "the thread measured the same growth on itself");
        check(usage.stack_bytes() >= baseline.stack_bytes(), "adding a thread does not shrink the stack total");
    }
    release = true;
    worker.join();
    check(find_stack(ram_usage(), "ram-test-worker") == nullptr, "a thread's stack leaves the snapshot when the thread exits");

    // Heap: memory from the system allocator and from mimalloc both show up.
    {
        constexpr usize block = 48 * 1024 * 1024;
        const RamUsage before = ram_usage();
        // `new` goes through mimalloc in this build; `malloc` is the system allocator every library without the override uses.
        void *system_block = std::malloc(block);
        g_sink = system_block;
        check(system_block != nullptr, "malloc hands out 48 MiB");
        if (system_block != nullptr) {
            std::memset(system_block, 1, block);
            check(static_cast<volatile char *>(system_block)[block / 2] == 1, "the malloc block is real memory");
        }
        void *mimalloc_block = allocate(block);
        check(mimalloc_block != nullptr, "mimalloc hands out 48 MiB");
        if (mimalloc_block != nullptr) {
            std::memset(mimalloc_block, 2, block);
        }
        const RamUsage during = ram_usage();
        check(during.heap_bytes() >= before.heap_bytes() + block, "48 MiB from each allocator raise the heap total by at least 48 MiB");
        check(during.mimalloc_bytes >= before.mimalloc_bytes + block - block / 8, "the mimalloc share rose by about 48 MiB");
        if (during.system_heap.measured) {
            check(during.system_heap.in_use_bytes >= before.system_heap.in_use_bytes + block - block / 8, "the system allocator's in-use bytes rose by about 48 MiB");
            check(during.system_heap.committed_bytes >= during.system_heap.in_use_bytes / 2, "committed memory covers the bytes in use");
        }
        check(during.resident_bytes >= before.resident_bytes + block, "the OS resident set rose with the touched memory");
        deallocate(mimalloc_block);
        std::free(system_block);
    }

    // Accounts: measured at snapshot time, gone when the handle is.
    {
        std::atomic<usize> bytes{1000};
        RamAccountHandle account = register_ram_account("test-scene", [&bytes] { return bytes.load(); });
        check(account.active(), "a registered account is active");
        RamUsage usage = ram_usage();
        check(usage.accounts.size() == 1 && usage.accounts[0].name.cpp_string() == "test-scene" && usage.accounts[0].bytes == 1000, "the account reports its bytes");
        bytes = 4096;
        usage = ram_usage();
        check(usage.accounts.size() == 1 && usage.accounts[0].bytes == 4096, "the account is measured again on every snapshot");
        check(usage.accounted_bytes() == 4096, "accounted bytes sum the accounts");
        const UString text = format_ram_usage(usage);
        check(text.cpp_string().find("test-scene") != std::string::npos, "the report names the account");
        account.release();
        check(!account.active() && ram_usage().accounts.empty(), "a released account is no longer measured");
    }

    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
