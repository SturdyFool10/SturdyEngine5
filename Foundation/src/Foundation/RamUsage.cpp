// @pre
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <system_error>
#include <Foundation/Foundation.hpp>
#include <Foundation/RamUsage.hpp>

#if defined(__EMSCRIPTEN__)
    #include <emscripten/stack.h>
#elif defined(_WIN32)
    #include <windows.h>

    #include <tlhelp32.h>
#elif defined(__APPLE__)
    #include <malloc/malloc.h>
    #include <mach/mach.h>
    #include <pthread.h>
    #include <sys/mman.h>
    #include <unistd.h>
#elif defined(__linux__)
    #include <malloc.h>
    #include <pthread.h>
    #include <sys/mman.h>
    #include <unistd.h>
#endif
// @code

namespace SFT::Foundation::Memory {

    struct RamAccountHandle::Entry {
        UString name;
        RamMeasureFn measure;
        /// Held while `measure` runs and while the account is removed, so removal waits for a measurement in flight.
        std::mutex mutex;
        bool released = false;
    };

} // namespace SFT::Foundation::Memory

namespace {

    using SFT::Foundation::u64;
    using SFT::Foundation::usize;
    using namespace SFT::Foundation::Memory;

    // ---- Stack bounds and residency, per platform --------------------------------------------------------------------------------------

    struct StackBounds {
        std::uintptr_t low = 0;
        std::uintptr_t high = 0;
        [[nodiscard]] bool valid() const noexcept { return high > low; }
    };

    /// The calling thread's stack, from the OS. Stacks grow downward on every architecture the engine targets (x86-64, arm64, wasm32), so the
    /// stack pointer sits at `low` when the stack is full and near `high` when it is empty.
    [[nodiscard]] StackBounds current_stack_bounds() noexcept {
#if defined(__EMSCRIPTEN__)
        return {emscripten_stack_get_end(), emscripten_stack_get_base()};
#elif defined(_WIN32)
        ULONG_PTR low = 0;
        ULONG_PTR high = 0;
        GetCurrentThreadStackLimits(&low, &high);
        return {static_cast<std::uintptr_t>(low), static_cast<std::uintptr_t>(high)};
#elif defined(__APPLE__)
        const pthread_t self = pthread_self();
        const auto high = reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(self));
        const std::size_t size = pthread_get_stacksize_np(self);
        return {high - size, high};
#elif defined(__linux__)
        pthread_attr_t attributes;
        if (pthread_getattr_np(pthread_self(), &attributes) != 0) {
            return {};
        }
        void *address = nullptr;
        std::size_t size = 0;
        const int status = pthread_attr_getstack(&attributes, &address, &size);
        pthread_attr_destroy(&attributes);
        if (status != 0) {
            return {};
        }
        const auto low = reinterpret_cast<std::uintptr_t>(address);
        return {low, low + size};
#else
        return {};
#endif
    }

#if defined(__APPLE__) || defined(__linux__)
    /// Whether the page at `address` is mapped and backed by physical memory.
    [[nodiscard]] bool page_is_resident(std::uintptr_t address) noexcept {
        unsigned char residency = 0;
    #if defined(__APPLE__)
        const int status = mincore(reinterpret_cast<void *>(address), 1, reinterpret_cast<char *>(&residency));
    #else
        const int status = mincore(reinterpret_cast<void *>(address), 1, &residency);
    #endif
        return status == 0 && (residency & 1u) != 0;
    }

#endif

    /// How many bytes of `[bounds.low, bounds.high)` are backed by physical memory.
    [[nodiscard]] usize committed_bytes_in(StackBounds bounds) noexcept {
        if (!bounds.valid()) {
            return 0;
        }
#if defined(__EMSCRIPTEN__)
        // The wasm stack lives inside linear memory, which is committed whole.
        return static_cast<usize>(bounds.high - bounds.low);
#elif defined(_WIN32)
        usize committed = 0;
        std::uintptr_t cursor = bounds.low;
        while (cursor < bounds.high) {
            MEMORY_BASIC_INFORMATION region{};
            if (VirtualQuery(reinterpret_cast<const void *>(cursor), &region, sizeof(region)) == 0) {
                break;
            }
            const std::uintptr_t region_end = std::min<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize, bounds.high);
            if (region.State == MEM_COMMIT && (region.Protect & PAGE_GUARD) == 0) {
                committed += static_cast<usize>(region_end - cursor);
            }
            if (region_end <= cursor) {
                break;
            }
            cursor = region_end;
        }
        return committed;
#elif defined(__APPLE__) || defined(__linux__)
        const long page_result = sysconf(_SC_PAGESIZE);
        if (page_result <= 0) {
            return 0;
        }
        const auto page = static_cast<std::uintptr_t>(page_result);
        const std::uintptr_t low = bounds.low & ~(page - 1);
        // `mincore` fails with ENOMEM for the whole range if any part is unmapped. The main thread's stack is mapped only as far as it has
        // grown, so probe in chunks and let an unmapped chunk count as nothing.
        constexpr usize chunk_pages = 64;
        unsigned char residency[chunk_pages];
        usize resident_pages = 0;
        std::uintptr_t chunk_end = bounds.high & ~(page - 1);
        while (chunk_end > low) {
            const std::uintptr_t chunk_begin = std::max<std::uintptr_t>(low, chunk_end - chunk_pages * page);
            const usize pages = static_cast<usize>((chunk_end - chunk_begin) / page);
    #if defined(__APPLE__)
            const int status = mincore(reinterpret_cast<void *>(chunk_begin), static_cast<std::size_t>(chunk_end - chunk_begin), reinterpret_cast<char *>(residency));
    #else
            const int status = mincore(reinterpret_cast<void *>(chunk_begin), static_cast<std::size_t>(chunk_end - chunk_begin), residency);
    #endif
            if (status == 0) {
                for (usize i = 0; i < pages; ++i) {
                    resident_pages += (residency[i] & 1u) != 0 ? 1 : 0;
                }
            } else if (page_is_resident(chunk_end - page)) {
                // The range straddles the end of the mapping (the main thread's stack, which grows downward on demand): count what is there.
                for (std::uintptr_t cursor = chunk_end; cursor > chunk_begin; cursor -= page) {
                    resident_pages += page_is_resident(cursor - page) ? 1 : 0;
                }
            }
            chunk_end = chunk_begin;
        }
        return resident_pages * static_cast<usize>(page);
#else
        return 0;
#endif
    }

    /// How many threads the OS says this process has; zero when that cannot be asked.
    [[nodiscard]] usize os_thread_count() noexcept {
#if defined(__linux__)
        std::error_code error;
        usize count = 0;
        for (std::filesystem::directory_iterator it{"/proc/self/task", error}, end; !error && it != end; it.increment(error)) {
            ++count;
        }
        return error ? 0 : count;
#elif defined(_WIN32)
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            return 0;
        }
        const DWORD process = GetCurrentProcessId();
        usize count = 0;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Thread32First(snapshot, &entry); more != 0; more = Thread32Next(snapshot, &entry)) {
            count += entry.th32OwnerProcessID == process ? 1 : 0;
        }
        CloseHandle(snapshot);
        return count;
#elif defined(__APPLE__)
        thread_act_array_t threads = nullptr;
        mach_msg_type_number_t count = 0;
        if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
            return 0;
        }
        for (mach_msg_type_number_t i = 0; i < count; ++i) {
            mach_port_deallocate(mach_task_self(), threads[i]);
        }
        vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_t));
        return count;
#else
        return 0;
#endif
    }

    // ---- Stack registry ----------------------------------------------------------------------------------------------------------------

    struct StackRecord {
        u64 id = 0;
        SFT::Foundation::UString name;
        StackBounds bounds;
    };

    struct StackRegistry {
        std::mutex mutex;
        std::vector<StackRecord> records;
        u64 next_id = 1;
    };

    /// Leaked on purpose: a thread can exit (and unregister) after static destruction has begun.
    [[nodiscard]] StackRegistry &stack_registry() {
        static StackRegistry *registry = new StackRegistry();
        return *registry;
    }

    /// Removes the calling thread's record when the thread exits.
    struct ThreadStackGuard {
        u64 id = 0;
        ~ThreadStackGuard() {
            if (id == 0) {
                return;
            }
            StackRegistry &registry = stack_registry();
            const std::scoped_lock lock{registry.mutex};
            std::erase_if(registry.records, [this](const StackRecord &record) { return record.id == id; });
        }
    };

    thread_local ThreadStackGuard t_stack_guard;

    /// Where the stack pointer is. Not inlined, so the local lives in a frame of its own below the caller's.
    [[gnu::noinline]] [[nodiscard]] std::uintptr_t stack_pointer_estimate() noexcept {
        volatile char probe = 0;
        return reinterpret_cast<std::uintptr_t>(&probe);
    }

    [[nodiscard]] StackUsage measure_stack(const StackRecord &record, bool is_current) {
        StackUsage usage;
        usage.thread_name = record.name;
        usage.thread_id = record.id;
        usage.measured = record.bounds.valid();
        if (!usage.measured) {
            return usage;
        }
        usage.reserved_bytes = static_cast<usize>(record.bounds.high - record.bounds.low);
        usage.committed_bytes = committed_bytes_in(record.bounds);
        if (is_current) {
            const std::uintptr_t sp = stack_pointer_estimate();
            if (sp >= record.bounds.low && sp <= record.bounds.high) {
                usage.depth_bytes = static_cast<usize>(record.bounds.high - sp);
                usage.depth_valid = true;
            }
        }
        return usage;
    }

    // ---- Account registry --------------------------------------------------------------------------------------------------------------

    struct AccountRegistry {
        std::mutex mutex;
        std::vector<std::shared_ptr<RamAccountHandle::Entry>> entries;
    };

    [[nodiscard]] AccountRegistry &account_registry() {
        static AccountRegistry *registry = new AccountRegistry();
        return *registry;
    }

    // ---- Formatting --------------------------------------------------------------------------------------------------------------------

    [[nodiscard]] std::string human_bytes(usize bytes) {
        ByteFormatOptions options;
        options.unit = bytes < 1'000'000 ? ByteUnit::Kilobytes : (bytes < 1'000'000'000 ? ByteUnit::Megabytes : ByteUnit::Gigabytes);
        if (bytes < 1'000) {
            options.unit = ByteUnit::Bytes;
        }
        return format_bytes(bytes, options);
    }

    [[maybe_unused]] const bool g_main_thread_registered = (track_current_thread_stack("main"), true);

} // namespace

namespace SFT::Foundation::Memory {

    void track_current_thread_stack(const ustr &name) noexcept {
        try {
            const StackBounds bounds = current_stack_bounds();
            StackRegistry &registry = stack_registry();
            const std::scoped_lock lock{registry.mutex};
            if (t_stack_guard.id != 0) {
                for (StackRecord &record : registry.records) {
                    if (record.id == t_stack_guard.id) {
                        record.name = UString{name};
                        return;
                    }
                }
            }
            StackRecord record;
            record.id = registry.next_id++;
            record.name = UString{name};
            record.bounds = bounds;
            t_stack_guard.id = record.id;
            registry.records.push_back(std::move(record));
        } catch (...) {
            // Out of memory while registering: the thread simply stays unregistered, and `unregistered_thread_count` shows it.
        }
    }

    StackUsage current_thread_stack() noexcept {
        try {
            StackRecord record;
            record.bounds = current_stack_bounds();
            record.id = t_stack_guard.id;
            StackRegistry &registry = stack_registry();
            {
                const std::scoped_lock lock{registry.mutex};
                for (const StackRecord &known : registry.records) {
                    if (known.id == record.id && record.id != 0) {
                        record.name = known.name;
                        break;
                    }
                }
            }
            return measure_stack(record, true);
        } catch (...) {
            return {};
        }
    }

    std::vector<StackUsage> thread_stacks() {
        StackRegistry &registry = stack_registry();
        std::vector<StackRecord> records;
        {
            const std::scoped_lock lock{registry.mutex};
            records = registry.records;
        }
        std::vector<StackUsage> stacks;
        stacks.reserve(records.size());
        for (const StackRecord &record : records) {
            stacks.push_back(measure_stack(record, record.id == t_stack_guard.id));
        }
        return stacks;
    }

    SystemHeapUsage system_heap_usage() noexcept {
        SystemHeapUsage usage;
#if defined(__GLIBC__) && defined(__linux__)
    #if __GLIBC_PREREQ(2, 33)
        const struct mallinfo2 info = mallinfo2();
        usage.in_use_bytes = static_cast<usize>(info.uordblks) + static_cast<usize>(info.hblkhd);
        usage.committed_bytes = static_cast<usize>(info.arena) + static_cast<usize>(info.hblkhd);
    #else
        const struct mallinfo info = mallinfo();
        usage.in_use_bytes = static_cast<usize>(static_cast<unsigned>(info.uordblks)) + static_cast<usize>(static_cast<unsigned>(info.hblkhd));
        usage.committed_bytes = static_cast<usize>(static_cast<unsigned>(info.arena)) + static_cast<usize>(static_cast<unsigned>(info.hblkhd));
    #endif
        usage.measured = true;
#elif defined(__APPLE__)
        malloc_statistics_t statistics{};
        malloc_zone_statistics(nullptr, &statistics);
        usage.in_use_bytes = statistics.size_in_use;
        usage.committed_bytes = statistics.size_allocated;
        usage.measured = true;
#elif defined(_WIN32)
        HANDLE heaps[64];
        const DWORD count = std::min<DWORD>(GetProcessHeaps(static_cast<DWORD>(std::size(heaps)), heaps), static_cast<DWORD>(std::size(heaps)));
        for (DWORD i = 0; i < count; ++i) {
            HEAP_SUMMARY summary{};
            summary.cb = sizeof(summary);
            if (HeapSummary(heaps[i], 0, &summary) != 0) {
                usage.in_use_bytes += static_cast<usize>(summary.cbAllocated);
                usage.committed_bytes += static_cast<usize>(summary.cbCommitted);
                usage.measured = true;
            }
        }
#endif
        return usage;
    }

    RamAccountHandle::~RamAccountHandle() { release(); }

    RamAccountHandle &RamAccountHandle::operator=(RamAccountHandle &&other) noexcept {
        if (this != &other) {
            release();
            entry_ = std::move(other.entry_);
        }
        return *this;
    }

    void RamAccountHandle::release() noexcept {
        if (entry_ == nullptr) {
            return;
        }
        std::shared_ptr<Entry> entry = std::move(entry_);
        {
            AccountRegistry &registry = account_registry();
            const std::scoped_lock lock{registry.mutex};
            std::erase(registry.entries, entry);
        }
        // A measurement that began before the entry left the registry holds this lock; wait for it, then make later ones a no-op.
        const std::scoped_lock lock{entry->mutex};
        entry->released = true;
        entry->measure = nullptr;
    }

    RamAccountHandle register_ram_account(UString name, RamMeasureFn measure) {
        auto entry = std::make_shared<RamAccountHandle::Entry>();
        entry->name = std::move(name);
        entry->measure = std::move(measure);
        AccountRegistry &registry = account_registry();
        {
            const std::scoped_lock lock{registry.mutex};
            registry.entries.push_back(entry);
        }
        return RamAccountHandle{std::move(entry)};
    }

    RamUsage ram_usage() {
        RamUsage usage;
        const HeapUsage heap = heap_usage();
        usage.mimalloc_bytes = heap.current_bytes;
        usage.resident_bytes = heap.current_resident_bytes;
        usage.system_heap = system_heap_usage();
        usage.stacks = thread_stacks();
        usage.os_thread_count = os_thread_count();

        std::vector<std::shared_ptr<RamAccountHandle::Entry>> entries;
        {
            AccountRegistry &registry = account_registry();
            const std::scoped_lock lock{registry.mutex};
            entries = registry.entries;
        }
        usage.accounts.reserve(entries.size());
        for (const auto &entry : entries) {
            const std::scoped_lock lock{entry->mutex};
            if (!entry->released && entry->measure) {
                usage.accounts.push_back({entry->name, entry->measure()});
            }
        }
        return usage;
    }

    UString format_ram_usage(const RamUsage &usage) {
        std::string text = std::format("RAM: {} resident | heap {} (mimalloc {}, system {}{}) | stack {} over {} threads | other {}", human_bytes(usage.resident_bytes),
                                       human_bytes(usage.heap_bytes()), human_bytes(usage.mimalloc_bytes), human_bytes(usage.system_heap.committed_bytes),
                                       usage.system_heap.measured ? "" : ", unmeasured", human_bytes(usage.stack_bytes()), usage.stacks.size(), human_bytes(usage.other_bytes()));
        for (const StackUsage &stack : usage.stacks) {
            text += std::format("\n  stack {}: {} committed of {} reserved", stack.thread_name.cpp_string(), human_bytes(stack.committed_bytes), human_bytes(stack.reserved_bytes));
            if (stack.depth_valid) {
                text += std::format(", depth {}", human_bytes(stack.depth_bytes));
            }
        }
        for (const RamAccountUsage &account : usage.accounts) {
            text += std::format("\n  account {}: {}", account.name.cpp_string(), human_bytes(account.bytes));
        }
        if (!usage.accounts.empty()) {
            text += std::format("\n  heap not claimed by any account: {}", human_bytes(usage.unaccounted_heap_bytes()));
        }
        if (const usize missing = usage.unregistered_thread_count(); missing != 0) {
            text += std::format("\n  {} OS threads have no registered stack", missing);
        }
        return UString{text};
    }

    void log_ram_usage(const char *tag) noexcept {
        try {
            log_info("[{}] {}", tag != nullptr ? tag : "ram", format_ram_usage(ram_usage()).cpp_string());
        } catch (...) {
        }
    }

} // namespace SFT::Foundation::Memory
