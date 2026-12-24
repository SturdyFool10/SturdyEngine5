#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <map>
#include <mutex>
#include <unordered_map>
#include <span>
#include <string>
#include <vector>

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>

namespace SFT::Renderer {

    /// Recycles the small host-visible buffers a frame uses for its constants and per-frame tables (`upload_transient_buffer`).
    ///
    /// Creating and destroying a buffer every frame for every effect costs an allocator call each way, and a new buffer handle each frame also
    /// means a new bind group each frame (nothing that names the buffer can be reused). A buffer given back when its frame has finished is
    /// handed out again for the next request of the same size class and usage, so a steady scene settles into creating none and its
    /// handles stay the same from frame to frame.
    ///
    /// Sizes are rounded up to powers of two from 256 bytes (a uniform/storage offset alignment every backend accepts) up to 1 MiB; bigger
    /// requests are not pooled. At most `kMaxFreePerClass` idle buffers of a class are kept.
    class TransientBufferPool {
      public:
        static constexpr u64 kMinBytes = 256;
        static constexpr u64 kMaxBytes = 1u << 20;
        static constexpr usize kMaxFreePerClass = 8;

        enum class Disposition : u8 {
            /// Not a buffer this pool made: the caller destroys it.
            NotPooled,
            /// Kept for reuse.
            Kept,
            /// Pooled, but the class is full: the caller destroys it (the pool has forgotten it).
            Surplus,
        };

        /// A buffer of at least `bytes` bytes with `usage`, from the pool when one is idle, else new. `generation` identifies the device the
        /// pool is serving; when it changes the pool forgets everything it holds (the old device took its buffers with it).
        [[nodiscard]] Core::RendererExpected<RHI::BufferHandle> acquire(RHI::RhiDevice &device, u64 generation, RHI::BufferUsage usage,
                                                                        u64 bytes, const char *label) {
            const u64 size_class = round_up(bytes);
            const bool pooled = size_class <= kMaxBytes;
            if (pooled) {
                std::lock_guard lock{mutex_};
                reset_for(generation);
                auto &idle = free_[Key{size_class, usage}];
                if (!idle.empty()) {
                    const RHI::BufferHandle buffer = idle.back();
                    idle.pop_back();
                    return buffer;
                }
            }
            auto buffer = device.create_buffer(RHI::BufferDesc{
                .size = pooled ? size_class : std::max<u64>(bytes, kMinBytes), .usage = usage, .memory = RHI::MemoryLocation::HostUpload, .label = label});
            if (!buffer) {
                return std::unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                                  std::format("{} {}: {}", "create", label, buffer.error().message)});
            }
            if (pooled) {
                std::lock_guard lock{mutex_};
                reset_for(generation);
                owned_.emplace(buffer->value, Key{size_class, usage});
            }
            return *buffer;
        }

        /// Gives `buffer` back once the GPU is done with it.
        [[nodiscard]] Disposition recycle(RHI::BufferHandle buffer) {
            std::lock_guard lock{mutex_};
            const auto found = owned_.find(buffer.value);
            if (found == owned_.end()) {
                return Disposition::NotPooled;
            }
            auto &idle = free_[found->second];
            if (idle.size() >= kMaxFreePerClass) {
                owned_.erase(found);
                return Disposition::Surplus;
            }
            idle.push_back(buffer);
            return Disposition::Kept;
        }

        /// Destroys every idle buffer (the busy ones are destroyed by whoever holds them) and forgets all.
        void destroy_idle(RHI::RhiDevice &device) {
            std::lock_guard lock{mutex_};
            for (auto &[key, idle] : free_) {
                (void)key;
                for (const RHI::BufferHandle buffer : idle) {
                    device.destroy_buffer(buffer);
                }
            }
            free_.clear();
            owned_.clear();
        }

        /// How many buffers sit idle (for tests and statistics).
        [[nodiscard]] usize idle_count() const {
            std::lock_guard lock{mutex_};
            usize total = 0;
            for (const auto &[key, idle] : free_) {
                (void)key;
                total += idle.size();
            }
            return total;
        }

      private:
        struct Key {
            u64 size_class = 0;
            RHI::BufferUsage usage{};
            [[nodiscard]] friend bool operator<(const Key &a, const Key &b) {
                return a.size_class != b.size_class ? a.size_class < b.size_class : static_cast<u32>(a.usage) < static_cast<u32>(b.usage);
            }
        };

        [[nodiscard]] static u64 round_up(u64 bytes) noexcept {
            u64 size = kMinBytes;
            while (size < bytes && size <= kMaxBytes) {
                size <<= 1;
            }
            return size;
        }

        void reset_for(u64 generation) {
            if (generation != generation_) {
                generation_ = generation;
                free_.clear(); // handles from a device that is gone
                owned_.clear();
            }
        }

        mutable std::mutex mutex_;
        u64 generation_ = 0;
        std::map<Key, std::vector<RHI::BufferHandle>> free_;
        std::unordered_map<u64, Key> owned_;
    };

    /// The buffers a frame (or a submitted frame) made for itself and must free when the GPU is done with it. A plain list of handles that also
    /// knows which pool the pooled ones came from; code that only appends handles works with it as it did with the vector.
    struct TransientBuffers : std::vector<RHI::BufferHandle> {
        TransientBufferPool *pool = nullptr;
        /// `Renderer::device_generation()` of the device the pool is serving.
        u64 device_generation = 0;
    };

    /// Frees a transient buffer: back to the pool when it came from there, else destroyed.
    inline void release_transient_buffer(RHI::RhiDevice &device, TransientBufferPool *pool, RHI::BufferHandle buffer) {
        if (!buffer) {
            return;
        }
        if (pool != nullptr && pool->recycle(buffer) == TransientBufferPool::Disposition::Kept) {
            return;
        }
        device.destroy_buffer(buffer);
    }

    /// A host-visible buffer holding `bytes` for this frame only: the handle is appended to `transient_buffers`
    /// (`FrameBuildContext::transient_buffers`), which the renderer releases once the frame has finished on the GPU. Comes from the
    /// renderer's recycling pool when `transient_buffers` has one.
    [[nodiscard]] inline Core::RendererExpected<RHI::BufferHandle> upload_transient_buffer(
        RHI::RhiDevice &device, TransientBuffers &transient_buffers, RHI::BufferUsage usage,
        std::span<const std::byte> bytes, const char *label) {
        Core::RendererExpected<RHI::BufferHandle> buffer =
            transient_buffers.pool != nullptr
                ? transient_buffers.pool->acquire(device, transient_buffers.device_generation, usage, bytes.size(), label)
                : [&]() -> Core::RendererExpected<RHI::BufferHandle> {
                      auto created = device.create_buffer(RHI::BufferDesc{.size = std::max<u64>(bytes.size(), 256u), .usage = usage,
                                                                           .memory = RHI::MemoryLocation::HostUpload, .label = label});
                      if (!created) {
                          return std::unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                                            std::format("{} {}: {}", "create", label, created.error().message)});
                      }
                      return *created;
                  }();
        if (!buffer) {
            return buffer;
        }
        transient_buffers.push_back(*buffer);
        if (!bytes.empty()) {
            if (auto written = device.write_buffer(*buffer, 0, bytes); !written) {
                return std::unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                                  std::format("{} {}: {}", "write", label, written.error().message)});
            }
        }
        return *buffer;
    }

} // namespace SFT::Renderer
