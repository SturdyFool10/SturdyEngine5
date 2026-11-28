// Batched device-local buffer writes (RhiDevice::write_buffers): ranges of one and of several buffers written in one call must land
// exactly where `write_buffer` would put them, in any order, with untouched bytes left alone. SKIPs (exit 0) without a Vulkan device.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Renderer/FrameUpload.hpp>
#include <Renderer/RendererModule.hpp>
#include <RHI/RHI.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <numeric>
#include <span>
#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {
    using namespace SFT;
    int g_failures = 0;
    void check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
    }

    /// The bytes of `source`, read back through a host-readback buffer.
    std::vector<u8> read_buffer(RHI::RhiDevice &device, RHI::BufferHandle source, u64 size) {
        auto readback = device.create_buffer(RHI::BufferDesc{.size = size, .usage = RHI::BufferUsage::TransferDst,
                                                              .memory = RHI::MemoryLocation::HostReadback, .label = "write test readback"});
        auto encoder = device.create_command_encoder(RHI::CommandEncoderDesc{.label = "write test readback"});
        if (!readback || !encoder) return {};
        (*encoder)->copy_buffer_to_buffer(source, *readback, RHI::BufferCopy{.src_offset = 0, .dst_offset = 0, .size = size});
        auto command_buffer = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{.label = "write test fence"});
        if (!command_buffer || !fence) return {};
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        if (!device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence,
                                           .flags = RHI::SubmitFlags::OneShot, .label = "write test submit"})) {
            return {};
        }
        auto waited = device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        std::vector<u8> bytes;
        if (waited && *waited) {
            if (auto mapped = device.map_buffer(*readback)) {
                bytes.assign(reinterpret_cast<const u8 *>(mapped->data()), reinterpret_cast<const u8 *>(mapped->data()) + size);
                device.unmap_buffer(*readback);
            }
        }
        device.destroy_fence(*fence);
        device.destroy_command_buffer(*command_buffer);
        device.destroy_buffer(*readback);
        return bytes;
    }

    std::vector<std::byte> pattern(usize count, u8 seed) {
        std::vector<std::byte> bytes(count);
        for (usize i = 0; i < count; ++i) bytes[i] = static_cast<std::byte>(static_cast<u8>(seed + i * 7));
        return bytes;
    }
} // namespace

int main() {
    // Take the staging path even on a GPU where device-local memory is host-visible (resizable BAR), where it would otherwise be skipped.
    setenv("STURDY_RHI_FORCE_STAGED_UPLOADS", "1", 1);
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "BufferWriteGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    Renderer::Renderer renderer;
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "BufferWriteGpuTest";
        info.window = &window;
        auto surface = renderer.initialize(info);
        if (!surface) {
            skip_reason = surface.error().message;
            return false;
        }
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    RHI::RhiDevice *device = renderer.rhi_device();
    if (device == nullptr) {
        std::cout << "SKIP: no RHI device\n";
        return 0;
    }

    const auto make = [&](u64 size) {
        auto buffer = device->create_buffer(RHI::BufferDesc{.size = size, .usage = RHI::BufferUsage::Storage | RHI::BufferUsage::TransferSrc |
                                                                                     RHI::BufferUsage::TransferDst,
                                                             .memory = RHI::MemoryLocation::DeviceLocal, .label = "write test buffer"});
        return buffer ? *buffer : RHI::BufferHandle{};
    };
    constexpr u64 kSize = 4096;
    const RHI::BufferHandle a = make(kSize);
    const RHI::BufferHandle b = make(kSize);
    check(a.is_valid() && b.is_valid(), "create the buffers");

    // Zero both, then write ranges of both in one call, out of order and not touching the bytes between.
    const std::vector<std::byte> zeros(kSize, std::byte{0});
    check(device->write_buffer(a, 0, zeros).has_value() && device->write_buffer(b, 0, zeros).has_value(), "clear");
    const auto first = pattern(100, 1);
    const auto second = pattern(333, 50);
    const auto third = pattern(1, 200);
    const auto fourth = pattern(1024, 9);
    const RHI::BufferWrite writes[] = {{.buffer = a, .offset = 512, .data = first},
                                       {.buffer = b, .offset = 4, .data = second},
                                       {.buffer = a, .offset = 3000, .data = third},
                                       {.buffer = b, .offset = 2048, .data = fourth}};
    check(device->write_buffers(writes).has_value(), "write_buffers succeeds");
    const auto expect_range = [&](const std::vector<u8> &bytes, u64 offset, const std::vector<std::byte> &want, const char *what) {
        bool same = bytes.size() >= offset + want.size();
        for (usize i = 0; same && i < want.size(); ++i) same = bytes[offset + i] == static_cast<u8>(want[i]);
        check(same, std::string{"range lands where asked: "} + what);
    };
    const auto a_bytes = read_buffer(*device, a, kSize);
    const auto b_bytes = read_buffer(*device, b, kSize);
    check(a_bytes.size() == kSize && b_bytes.size() == kSize, "read both back");
    if (a_bytes.size() == kSize && b_bytes.size() == kSize) {
        expect_range(a_bytes, 512, first, "a@512");
        expect_range(b_bytes, 4, second, "b@4");
        expect_range(a_bytes, 3000, third, "a@3000");
        expect_range(b_bytes, 2048, fourth, "b@2048");
        // Everything else is still zero.
        usize stray = 0;
        for (usize i = 0; i < kSize; ++i) {
            const bool in_a = (i >= 512 && i < 612) || i == 3000;
            const bool in_b = (i >= 4 && i < 337) || (i >= 2048 && i < 3072);
            if (!in_a && a_bytes[i] != 0) ++stray;
            if (!in_b && b_bytes[i] != 0) ++stray;
        }
        check(stray == 0, "untouched bytes stay untouched (" + std::to_string(stray) + " stray)");
    }
    // Same bytes as the one-at-a-time path.
    check(device->write_buffer(a, 0, zeros).has_value(), "clear again");
    check(device->write_buffer(a, 512, first).has_value() && device->write_buffer(a, 3000, third).has_value(), "single writes");
    const auto singles = read_buffer(*device, a, kSize);
    check(singles == a_bytes, "batched and single writes give the same bytes");
    // An empty batch and an empty range are fine; an unknown buffer is an error.
    check(device->write_buffers({}).has_value(), "an empty batch is a no-op");
    const RHI::BufferWrite empty_range[] = {{.buffer = a, .offset = 0, .data = {}}};
    check(device->write_buffers(empty_range).has_value(), "an empty range is a no-op");


    // Uploads do not wait for the GPU: many in a row with nothing submitted in between, then one readback that must see all of them.
    {
        constexpr u64 kChunk = 1024;
        constexpr u64 kCount = 300;
        const RHI::BufferHandle big = make(kChunk * kCount);
        std::vector<std::vector<std::byte>> expected;
        for (u64 i = 0; i < kCount; ++i) {
            expected.push_back(pattern(kChunk, static_cast<u8>(i)));
            check(device->write_buffer(big, i * kChunk, expected.back()).has_value(), "queued upload " + std::to_string(i));
        }
        const auto bytes = read_buffer(*device, big, kChunk * kCount);
        bool all = bytes.size() == kChunk * kCount;
        for (u64 i = 0; all && i < kCount; ++i) {
            all = std::equal(expected[i].begin(), expected[i].end(), reinterpret_cast<const std::byte *>(bytes.data()) + i * kChunk);
        }
        check(all, "300 unwaited uploads all land");
        device->destroy_buffer(big);
    }
    // Destroying a buffer right after writing it (its upload may still be running) is safe.
    for (int i = 0; i < 40; ++i) {
        const RHI::BufferHandle temp = make(64 * 1024);
        const auto data = pattern(64 * 1024, static_cast<u8>(i));
        check(device->write_buffer(temp, 0, data).has_value(), "write then destroy");
        device->destroy_buffer(temp);
    }
    // Several threads uploading at once, each to its own buffer.
    {
        constexpr int kThreads = 4;
        std::vector<RHI::BufferHandle> own;
        for (int t = 0; t < kThreads; ++t) own.push_back(make(8192));
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&, t] {
                for (int round = 0; round < 60; ++round) {
                    const auto data = pattern(512, static_cast<u8>(t * 31 + round));
                    if (!device->write_buffer(own[t], static_cast<u64>(round % 16) * 512, data).has_value()) {
                        ++g_failures;
                    }
                }
            });
        }
        for (std::thread &thread : threads) thread.join();
        for (int t = 0; t < kThreads; ++t) {
            const auto bytes = read_buffer(*device, own[t], 8192);
            bool ok = bytes.size() == 8192;
            // The last round that wrote each 512-byte slot decides its contents.
            for (int slot = 0; ok && slot < 16; ++slot) {
                int last = slot;
                while (last + 16 < 60) last += 16;
                const auto want = pattern(512, static_cast<u8>(t * 31 + last));
                ok = std::equal(want.begin(), want.end(), reinterpret_cast<const std::byte *>(bytes.data()) + slot * 512);
            }
            check(ok, "thread " + std::to_string(t) + "'s uploads landed in order");
            device->destroy_buffer(own[t]);
        }
    }

    // The per-frame constant buffer pool: a buffer given back is the one handed out next (same class and usage), the data written through it
    // is what the GPU reads, other usages and sizes get their own, a full class sheds the surplus, and a new device generation starts clean.
    {
        Renderer::TransientBufferPool pool;
        Renderer::TransientBuffers frame;
        frame.pool = &pool;
        frame.device_generation = 1;
        const auto first_bytes = pattern(100, 3);
        auto first = Renderer::upload_transient_buffer(*device, frame, RHI::BufferUsage::Uniform | RHI::BufferUsage::TransferSrc,
                                                       first_bytes, "pool test");
        check(first.has_value(), "pooled upload succeeds");
        if (first) {
            const auto bytes = read_buffer(*device, *first, 256);
            check(bytes.size() == 256 && std::equal(first_bytes.begin(), first_bytes.end(), reinterpret_cast<const std::byte *>(bytes.data())),
                  "pooled buffer holds the bytes written");
            check(frame.size() == 1, "the frame lists its transient buffer");
            check(pool.recycle(*first) == Renderer::TransientBufferPool::Disposition::Kept, "recycle keeps a pooled buffer");
            check(pool.idle_count() == 1, "one idle buffer");
            // Same size class and usage: the same buffer comes back, and holds the new bytes.
            Renderer::TransientBuffers next;
            next.pool = &pool;
            next.device_generation = 1;
            const auto second_bytes = pattern(200, 9);
            auto second = Renderer::upload_transient_buffer(*device, next, RHI::BufferUsage::Uniform | RHI::BufferUsage::TransferSrc,
                                                            second_bytes, "pool test");
            check(second.has_value() && second->value == first->value, "the recycled buffer is reused");
            check(pool.idle_count() == 0, "and it is no longer idle");
            if (second) {
                const auto bytes2 = read_buffer(*device, *second, 256);
                check(bytes2.size() == 256 && std::equal(second_bytes.begin(), second_bytes.end(), reinterpret_cast<const std::byte *>(bytes2.data())),
                      "a reused buffer holds the new bytes");
                // A different usage or a bigger class gets a different buffer.
                auto other_usage = Renderer::upload_transient_buffer(*device, next, RHI::BufferUsage::Storage | RHI::BufferUsage::TransferSrc,
                                                                     second_bytes, "pool test");
                auto bigger = Renderer::upload_transient_buffer(*device, next, RHI::BufferUsage::Uniform | RHI::BufferUsage::TransferSrc,
                                                                pattern(300, 1), "pool test");
                check(other_usage && bigger && other_usage->value != second->value && bigger->value != second->value &&
                          bigger->value != other_usage->value,
                      "other usage and other size classes are separate buffers");
                // Not from the pool: left to the caller.
                check(pool.recycle(RHI::BufferHandle{0xFFFFFF}) == Renderer::TransientBufferPool::Disposition::NotPooled,
                      "a foreign handle is not pooled");
                // Shedding: eight idle per class at most.
                std::vector<RHI::BufferHandle> many;
                Renderer::TransientBuffers lots;
                lots.pool = &pool;
                lots.device_generation = 1;
                for (int i = 0; i < 10; ++i) {
                    auto extra = Renderer::upload_transient_buffer(*device, lots, RHI::BufferUsage::Uniform | RHI::BufferUsage::TransferSrc,
                                                                   pattern(64, 1), "pool test");
                    if (extra) many.push_back(*extra);
                }
                int kept = 0;
                int surplus = 0;
                for (const RHI::BufferHandle h : many) {
                    const auto d = pool.recycle(h);
                    if (d == Renderer::TransientBufferPool::Disposition::Kept) ++kept;
                    if (d == Renderer::TransientBufferPool::Disposition::Surplus) {
                        ++surplus;
                        device->destroy_buffer(h);
                    }
                }
                check(kept == 8 && surplus == 2, "a class keeps at most eight idle buffers");
                // A new device generation forgets what the pool held.
                const usize idle_before = pool.idle_count();
                Renderer::TransientBuffers fresh;
                fresh.pool = &pool;
                fresh.device_generation = 2;
                auto after = Renderer::upload_transient_buffer(*device, fresh, RHI::BufferUsage::Uniform | RHI::BufferUsage::TransferSrc,
                                                               pattern(10, 1), "pool test");
                check(idle_before > 0 && pool.idle_count() == 0 && after.has_value(), "a new device generation starts with an empty pool");
                // Everything idle is freed on request.
                if (after) {
                    (void)pool.recycle(*after);
                }
                pool.destroy_idle(*device);
                check(pool.idle_count() == 0, "destroy_idle empties the pool");
            }
        }
    }

    // How much not waiting buys (printed, not asserted): 300 staged uploads of 4 KiB, queued as they come, against the same uploads with a
    // wait for the GPU after each one, which is what every upload used to do.
    {
        constexpr u64 kChunk = 4096;
        constexpr u64 kCount = 300;
        const RHI::BufferHandle target = make(kChunk * kCount);
        const auto data = pattern(kChunk, 5);
        const auto time_it = [&](bool wait_each) {
            const auto start = std::chrono::steady_clock::now();
            for (u64 i = 0; i < kCount; ++i) {
                (void)device->write_buffer(target, i * kChunk, data);
                if (wait_each) device->wait_idle();
            }
            device->wait_idle();
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        };
        (void)time_it(false); // warm up
        const double queued = std::min(time_it(false), time_it(false));
        const double waited = std::min(time_it(true), time_it(true));
        std::cout << "300 staged 4 KiB uploads: queued " << queued << " ms, waiting after each " << waited << " ms ("
                  << (queued > 0.0 ? waited / queued : 0.0) << "x)\n";
        device->destroy_buffer(target);
    }
    device->wait_idle();
    device->destroy_buffer(a);
    device->destroy_buffer(b);
    if (g_failures == 0) {
        std::cout << "BufferWriteGpuTest passed\n";
    }
    return g_failures == 0 ? 0 : 1;
}
