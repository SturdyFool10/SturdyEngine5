// The RHI handle table every backend uses (here through the Vulkan and D3D12 names, and its extra operations): lookups need no lock, stale handles miss, slots are reused with a new generation, and lookups from many
// threads while others insert and erase never see a wrong or half-built object.

#include <Core/D3D12/RHI/D3D12ResourcePool.hpp>
#include <Core/Vulkan/Rhi/VulkanRhiResourcePool.hpp>
#include <RHI/HandlePool.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#undef assert
#define assert(condition)               \
    ((condition) ? static_cast<void>(0) \
                 : (std::fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition), std::abort()))

namespace {
    using namespace SFT;
    struct Tag {};
    struct Handle {
        u64 value = 0;
    };
    static std::atomic<int> g_alive{0};
    struct Record {
        u64 id = 0;
        std::string payload;
        explicit Record(u64 i) : id(i), payload("record " + std::to_string(i)) { ++g_alive; }
        Record(Record &&other) noexcept : id(other.id), payload(std::move(other.payload)) { ++g_alive; }
        ~Record() { --g_alive; }
    };
    using Pool = Core::Vulkan::VulkanRhiResourcePool<Handle, Record>;
    using D3D12Pool = D3D12::D3D12ResourcePool<Handle, Record>;
    static_assert(std::is_same_v<Pool, RHI::HandlePool<Handle, Record>> && std::is_same_v<D3D12Pool, Pool>, "one table for every backend");
} // namespace

int main() {
    {
        Pool pool;
        assert(pool.find(Handle{0}) == nullptr);
        assert(pool.find(Handle{12345}) == nullptr);

        const Handle a = pool.insert(Record{1});
        const Handle b = pool.insert(Record{2});
        assert(a.value != 0 && b.value != 0 && a.value != b.value);
        assert(pool.find(a) != nullptr && pool.find(a)->id == 1);
        assert(pool.find(b)->payload == "record 2");
        assert(g_alive == 2);

        // Erased: the handle misses, the object is destroyed.
        pool.erase(a);
        assert(pool.find(a) == nullptr && g_alive == 1);
        pool.erase(a); // erasing again is harmless
        assert(g_alive == 1);

        // The slot is reused, but the old handle must not find the new object.
        const Handle c = pool.insert(Record{3});
        assert(pool.find(c) != nullptr && pool.find(c)->id == 3);
        assert(pool.find(a) == nullptr);
        assert(c.value != a.value);

        // Growth past one chunk keeps earlier objects at their addresses.
        std::vector<Handle> many;
        const Record *first = pool.find(b);
        for (u64 i = 0; i < 2000; ++i) many.push_back(pool.insert(Record{100 + i}));
        assert(pool.find(b) == first);
        for (u64 i = 0; i < many.size(); ++i) assert(pool.find(many[i])->id == 100 + i);

        // Drain visits every live object once, then the pool is empty.
        int visited = 0;
        pool.drain([&](Record &) { ++visited; });
        assert(visited == 2002); // b, c and the 2000
        assert(g_alive == 0);
        assert(pool.find(b) == nullptr && pool.find(many[5]) == nullptr);
        const Handle after = pool.insert(Record{7});
        assert(pool.find(after)->id == 7);
    }
    assert(g_alive == 0); // destroying a pool destroys what is left in it


    // The operations the D3D12 and WebGPU backends use on top of find/insert/erase.
    {
        D3D12Pool pool;
        const Handle a = pool.insert(Record{11});
        const Handle b = pool.insert(Record{12});
        const Handle c = pool.insert(Record{13});
        // extract moves the object out and kills the handle.
        auto taken = pool.extract(b);
        assert(taken.has_value() && taken->id == 12 && taken->payload == "record 12");
        assert(pool.find(b) == nullptr && !pool.extract(b).has_value());
        // erase with a destroy callback sees the object first.
        u64 seen = 0;
        pool.erase(a, [&](Record &record) { seen = record.id; });
        assert(seen == 11 && pool.find(a) == nullptr);
        pool.erase(a, [&](Record &) { seen = 999; }); // already gone: the callback is not called
        assert(seen == 11);
        // for_each visits what is live.
        u64 sum = 0;
        pool.for_each([&](Record &record) { sum += record.id; });
        assert(sum == 13);
        assert(pool.find(c)->id == 13);
    }
    assert(g_alive == 0);

    // Readers on several threads while one thread inserts and erases: a handle found is always the object it was issued for.
    {
        Pool pool;
        std::vector<Handle> stable;
        for (u64 i = 0; i < 64; ++i) stable.push_back(pool.insert(Record{1000 + i}));
        std::atomic<bool> stop{false};
        std::atomic<u64> bad{0};
        std::atomic<u64> lookups{0};
        std::vector<std::thread> readers;
        for (int t = 0; t < 4; ++t) {
            readers.emplace_back([&] {
                while (!stop.load(std::memory_order_relaxed)) {
                    for (u64 i = 0; i < stable.size(); ++i) {
                        const Record *record = pool.find(stable[i]);
                        if (record == nullptr || record->id != 1000 + i) bad.fetch_add(1);
                        lookups.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        std::vector<Handle> churn;
        for (int round = 0; round < 2000; ++round) {
            for (u64 i = 0; i < 16; ++i) churn.push_back(pool.insert(Record{5000 + i}));
            for (const Handle h : churn) pool.erase(h);
            churn.clear();
        }
        stop = true;
        for (std::thread &reader : readers) reader.join();
        assert(bad == 0);
        assert(lookups > 0);
    }
    assert(g_alive == 0);
    std::puts("VulkanRhiResourcePoolTest passed");
    return 0;
}
