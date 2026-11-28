// Handle lookup throughput: the shared generational pool (RHI/HandlePool.hpp) against what the Vulkan backend used before it (an unordered_map
// under a std::shared_mutex), with 1 and 4 threads looking handles up. Prints; asserts only that the new pool is not slower with 4 threads.

#include <RHI/HandlePool.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
    using namespace SFT;
    struct Handle {
        u64 value = 0;
    };
    struct Record {
        u64 payload[6]{};
    };

    class OldPool {
      public:
        Handle insert(Record &&r) {
            const u64 id = next_.fetch_add(1);
            std::unique_lock lock{mutex_};
            map_.emplace(id, std::move(r));
            return Handle{id};
        }
        Record *find(Handle h) {
            std::shared_lock lock{mutex_};
            auto it = map_.find(h.value);
            return it != map_.end() ? &it->second : nullptr;
        }

      private:
        std::atomic<u64> next_{1};
        std::shared_mutex mutex_;
        std::unordered_map<u64, Record> map_;
    };

    template <typename Pool>
    double run(Pool &pool, const std::vector<Handle> &handles, int threads, u64 lookups_per_thread) {
        std::atomic<u64> sink{0};
        const auto start = std::chrono::steady_clock::now();
        std::vector<std::thread> workers;
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&, t] {
                u64 local = 0;
                u64 at = static_cast<u64>(t) * 7919;
                for (u64 i = 0; i < lookups_per_thread; ++i) {
                    at = (at * 1103515245u + 12345u);
                    const Record *record = pool.find(handles[(at >> 8) % handles.size()]);
                    local += record != nullptr ? record->payload[0] + 1 : 0;
                }
                sink.fetch_add(local);
            });
        }
        for (auto &w : workers) w.join();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return seconds * 1.0e9 / static_cast<double>(lookups_per_thread);
    }
} // namespace

int main() {
    constexpr u64 kObjects = 2000;
    constexpr u64 kLookups = 4'000'000;
    RHI::HandlePool<Handle, Record> fresh;
    OldPool old;
    std::vector<Handle> fresh_handles, old_handles;
    for (u64 i = 0; i < kObjects; ++i) {
        fresh_handles.push_back(fresh.insert(Record{}));
        old_handles.push_back(old.insert(Record{}));
    }
    double new1 = 0, old1 = 0, new4 = 0, old4 = 0;
    for (int round = 0; round < 3; ++round) { // best of three
        const double a = run(fresh, fresh_handles, 1, kLookups), b = run(old, old_handles, 1, kLookups);
        const double c = run(fresh, fresh_handles, 4, kLookups), d = run(old, old_handles, 4, kLookups);
        new1 = round == 0 ? a : std::min(new1, a);
        old1 = round == 0 ? b : std::min(old1, b);
        new4 = round == 0 ? c : std::min(new4, c);
        old4 = round == 0 ? d : std::min(old4, d);
    }
    std::printf("handle lookup, ns per lookup per thread (lower is better)\n");
    std::printf("  1 thread : new %.1f   old %.1f   (%.1fx)\n", new1, old1, old1 / new1);
    std::printf("  4 threads: new %.1f   old %.1f   (%.1fx)\n", new4, old4, old4 / new4);
    if (new4 > old4) {
        std::fprintf(stderr, "the new pool is slower than the old one with four threads\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
