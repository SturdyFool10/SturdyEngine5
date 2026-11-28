#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <utility>
#include <vector>
#pragma endregion

namespace SFT::RHI {

    /// Handle table behind every RHI resource type of every backend (buffers, textures, pipelines, bind groups, ...).
    ///
    /// `find()` runs at least once per bound resource per draw call, so it is the single hottest call in this backend's command-recording
    /// path, and several encoders (one per window's render thread, plus async compute) call it at once on the *same* pools. The table is
    /// therefore built so a lookup takes **no lock and writes nothing shared**:
    ///
    ///  - A handle is a slot index and a generation. Slots live in fixed-size chunks that are never moved or freed while the pool lives, and
    ///    a chunk's address is published once through an atomic pointer, so a lookup is two loads and an index (no hashing, no node to chase,
    ///    and objects created together sit together).
    ///  - Each slot has a generation that is odd while the slot holds an object and even while it is free. A lookup compares it to the
    ///    handle's, so a handle to a destroyed resource misses (also when the slot has been reused), exactly as a hash-table lookup did.
    ///  - `insert`, `erase` and `drain` (once per resource lifetime, not once per draw) serialize on a mutex; they never block a lookup.
    ///
    /// The earlier design (an unordered map under a `std::shared_mutex`) let readers run together but still made every reader increment the
    /// lock's reader count, a write to one shared cache line from every recording thread.
    ///
    /// As before, the pointer `find()` returns is not protected against the resource being erased on another thread; callers destroy
    /// resources only when nothing is using them.
    template <typename HandleT, typename Stored>
    class HandlePool {
      public:
        HandlePool() = default;
        HandlePool(const HandlePool &) = delete;
        HandlePool &operator=(const HandlePool &) = delete;
        ~HandlePool() { destroy_all(); }

        /// Inserts the supplied value and returns the handle that finds it.
        [[nodiscard]] HandleT insert(Stored &&object) {
            std::lock_guard lock{mutex_};
            u32 index;
            if (!free_.empty()) {
                index = free_.back();
                free_.pop_back();
            } else {
                index = slot_count_++;
                const u32 chunk_index = index >> kChunkBits;
                if (chunk_index >= kMaxChunks) {
                    --slot_count_;
                    return HandleT{0};
                }
                if (chunks_[chunk_index].load(std::memory_order_relaxed) == nullptr) {
                    chunks_[chunk_index].store(new Slot[kChunkSize], std::memory_order_release);
                }
            }
            Slot &slot = slot_at(index);
            ::new (static_cast<void *>(slot.storage)) Stored(std::move(object));
            const u32 generation = slot.generation.load(std::memory_order_relaxed) + 1; // even -> odd: now alive
            slot.generation.store(generation, std::memory_order_release);
            return HandleT{(static_cast<u64>(generation) << 32) | (static_cast<u64>(index) + 1u)};
        }

        /// The object `handle` names, or null when it was never issued here or has been erased.
        [[nodiscard]] Stored *find(HandleT handle) noexcept {
            Slot *slot = locate(handle.value);
            return slot != nullptr ? std::launder(reinterpret_cast<Stored *>(slot->storage)) : nullptr;
        }

        [[nodiscard]] const Stored *find(HandleT handle) const noexcept {
            const Slot *slot = locate(handle.value);
            return slot != nullptr ? std::launder(reinterpret_cast<const Stored *>(slot->storage)) : nullptr;
        }

        /// Destroys the object `handle` names, if it still names one.
        void erase(HandleT handle) noexcept {
            std::lock_guard lock{mutex_};
            Slot *slot = locate(handle.value);
            if (slot == nullptr) {
                return;
            }
            release(*slot, static_cast<u32>((handle.value & 0xFFFFFFFFu) - 1u));
        }

        /// `destroy(object)` on the object `handle` names, then destroys it: for backends that must release a native resource first.
        template <typename Destroy>
        void erase(HandleT handle, Destroy &&destroy) noexcept {
            std::lock_guard lock{mutex_};
            Slot *slot = locate(handle.value);
            if (slot == nullptr) {
                return;
            }
            destroy(*std::launder(reinterpret_cast<Stored *>(slot->storage)));
            release(*slot, static_cast<u32>((handle.value & 0xFFFFFFFFu) - 1u));
        }

        /// Moves the object `handle` names out of the pool (leaving the handle dead), or nothing if it names none.
        [[nodiscard]] std::optional<Stored> extract(HandleT handle) noexcept {
            std::lock_guard lock{mutex_};
            Slot *slot = locate(handle.value);
            if (slot == nullptr) {
                return std::nullopt;
            }
            std::optional<Stored> moved(std::move(*std::launder(reinterpret_cast<Stored *>(slot->storage))));
            release(*slot, static_cast<u32>((handle.value & 0xFFFFFFFFu) - 1u));
            return moved;
        }

        /// Calls `fn(object)` on every live object, in slot order. Inserts and erases wait while it runs.
        template <typename Fn>
        void for_each(Fn &&fn) {
            std::lock_guard lock{mutex_};
            for (u32 index = 0; index < slot_count_; ++index) {
                Slot &slot = slot_at(index);
                if ((slot.generation.load(std::memory_order_relaxed) & 1u) != 0u) {
                    fn(*std::launder(reinterpret_cast<Stored *>(slot.storage)));
                }
            }
        }

        /// Calls `destroy(object)` on every live object, then destroys them all and empties the pool.
        template <typename Destroy>
        void drain(Destroy &&destroy) noexcept {
            std::lock_guard lock{mutex_};
            for (u32 index = 0; index < slot_count_; ++index) {
                Slot &slot = slot_at(index);
                if ((slot.generation.load(std::memory_order_relaxed) & 1u) != 0u) {
                    destroy(*std::launder(reinterpret_cast<Stored *>(slot.storage)));
                    release(slot, index);
                }
            }
        }

      private:
        static constexpr u32 kChunkBits = 8;
        static constexpr u32 kChunkSize = 1u << kChunkBits;
        static constexpr u32 kMaxChunks = 4096; // a million objects per pool

        struct Slot {
            alignas(Stored) unsigned char storage[sizeof(Stored)];
            std::atomic<u32> generation{0};
        };

        [[nodiscard]] Slot &slot_at(u32 index) const noexcept {
            return chunks_[index >> kChunkBits].load(std::memory_order_acquire)[index & (kChunkSize - 1u)];
        }

        /// The live slot `value` (a handle) names, or null.
        [[nodiscard]] Slot *locate(u64 value) const noexcept {
            const u32 low = static_cast<u32>(value & 0xFFFFFFFFu);
            const u32 generation = static_cast<u32>(value >> 32);
            if (low == 0u || (generation & 1u) == 0u) {
                return nullptr;
            }
            const u32 index = low - 1u;
            const u32 chunk_index = index >> kChunkBits;
            if (chunk_index >= kMaxChunks) {
                return nullptr;
            }
            Slot *chunk = chunks_[chunk_index].load(std::memory_order_acquire);
            if (chunk == nullptr) {
                return nullptr;
            }
            Slot &slot = chunk[index & (kChunkSize - 1u)];
            return slot.generation.load(std::memory_order_acquire) == generation ? &slot : nullptr;
        }

        /// Marks the slot free (so lookups miss at once), destroys its object, and makes the index reusable. Holds `mutex_`.
        void release(Slot &slot, u32 index) noexcept {
            slot.generation.store(slot.generation.load(std::memory_order_relaxed) + 1, std::memory_order_release); // odd -> even
            std::launder(reinterpret_cast<Stored *>(slot.storage))->~Stored();
            free_.push_back(index);
        }

        void destroy_all() noexcept {
            for (u32 index = 0; index < slot_count_; ++index) {
                Slot &slot = slot_at(index);
                if ((slot.generation.load(std::memory_order_relaxed) & 1u) != 0u) {
                    std::launder(reinterpret_cast<Stored *>(slot.storage))->~Stored();
                }
            }
            for (auto &chunk : chunks_) {
                delete[] chunk.exchange(nullptr, std::memory_order_relaxed);
            }
            slot_count_ = 0;
            free_.clear();
        }

        std::mutex mutex_;
        std::vector<u32> free_;
        u32 slot_count_ = 0;
        std::array<std::atomic<Slot *>, kMaxChunks> chunks_{};
    };

} // namespace SFT::RHI
