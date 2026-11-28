#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <utility>
#include <vector>

namespace SFT::UI {

    /// A flat hash table from a 32-bit element id to a small value, built for the per-frame lookups the UI does (bounds, press serials,
    /// tween state): open addressing with linear probing, keys in an array of their own so a probe walks 16 keys per cache line and only
    /// touches the value array on a hit, and storage that is reused from frame to frame instead of one heap node per entry.
    ///
    /// Id 0 is the empty marker; `IdTable` maps a stored id of 0 to 1, so every id is usable (two ids that differ only that way collide, as
    /// they would in any 32-bit hash). There is no erase: a frame rebuilds its table with `clear()` and fresh inserts, which also keeps
    /// the probe chains short.
    template <class T>
    class IdTable {
      public:
        [[nodiscard]] T *find(u32 id) noexcept {
            const usize slot = locate(canonical(id));
            return slot == npos ? nullptr : &values_[slot];
        }
        [[nodiscard]] const T *find(u32 id) const noexcept {
            const usize slot = locate(canonical(id));
            return slot == npos ? nullptr : &values_[slot];
        }
        [[nodiscard]] bool contains(u32 id) const noexcept { return find(id) != nullptr; }

        /// Stores `value` under `id`, replacing what was there. Returns the stored value.
        T &insert_or_assign(u32 id, T value) {
            const u32 key = canonical(id);
            if ((count_ + 1) * 2 > keys_.size()) {
                grow(keys_.empty() ? 16 : keys_.size() * 2);
            }
            const usize mask = keys_.size() - 1;
            usize slot = hash(key) & mask;
            while (keys_[slot] != 0 && keys_[slot] != key) {
                slot = (slot + 1) & mask;
            }
            if (keys_[slot] == 0) {
                keys_[slot] = key;
                ++count_;
            }
            values_[slot] = std::move(value);
            return values_[slot];
        }

        /// Empties the table and keeps its storage.
        void clear() noexcept {
            std::fill(keys_.begin(), keys_.end(), u32{0});
            count_ = 0;
        }
        /// Makes room for `entries` ids without growing.
        void reserve(usize entries) {
            const usize wanted = std::bit_ceil(std::max<usize>(16, entries * 2));
            if (wanted > keys_.size()) {
                grow(wanted);
            }
        }
        [[nodiscard]] usize size() const noexcept { return count_; }
        [[nodiscard]] bool empty() const noexcept { return count_ == 0; }

        /// Calls `fn(id, value)` for every entry, in storage order (not insertion order).
        template <class Fn>
        void for_each(Fn &&fn) const {
            for (usize slot = 0; slot < keys_.size(); ++slot) {
                if (keys_[slot] != 0) {
                    fn(keys_[slot], values_[slot]);
                }
            }
        }
        template <class Fn>
        void for_each(Fn &&fn) {
            for (usize slot = 0; slot < keys_.size(); ++slot) {
                if (keys_[slot] != 0) {
                    fn(keys_[slot], values_[slot]);
                }
            }
        }

      private:
        static constexpr usize npos = static_cast<usize>(-1);

        [[nodiscard]] static constexpr u32 canonical(u32 id) noexcept { return id == 0 ? 1u : id; }
        /// Clay ids are already well mixed, but a table of small sequential ids (tests, hand-made ids) is not: one multiply spreads them.
        [[nodiscard]] static constexpr usize hash(u32 key) noexcept {
            return static_cast<usize>((key * 0x9E3779B1u) >> 7u) ^ key;
        }

        [[nodiscard]] usize locate(u32 key) const noexcept {
            if (keys_.empty()) {
                return npos;
            }
            const usize mask = keys_.size() - 1;
            usize slot = hash(key) & mask;
            while (keys_[slot] != 0) {
                if (keys_[slot] == key) {
                    return slot;
                }
                slot = (slot + 1) & mask;
            }
            return npos;
        }

        void grow(usize capacity) {
            std::vector<u32> old_keys = std::move(keys_);
            std::vector<T> old_values = std::move(values_);
            keys_.assign(capacity, 0u);
            values_.assign(capacity, T{});
            count_ = 0;
            for (usize slot = 0; slot < old_keys.size(); ++slot) {
                if (old_keys[slot] != 0) {
                    insert_or_assign(old_keys[slot], std::move(old_values[slot]));
                }
            }
        }

        std::vector<u32> keys_;
        std::vector<T> values_;
        usize count_ = 0;
    };

} // namespace SFT::UI
