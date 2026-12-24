#pragma once

#include <Foundation/Foundation.hpp>

#include <bitset>
#include <concepts>
#include <initializer_list>
#include <type_traits>

namespace SFT::Foundation {

    /// A set of named boolean flags stored as one bit each in a `std::bitset`, indexed by an enum.
    ///
    /// The enum's enumerators must run 0, 1, 2, ... and end with a `Count` enumerator (which is not a flag). A struct with a dozen flags
    /// then holds them in two bytes in one place instead of a dozen bool slots scattered among its wider members:
    ///
    ///     enum class VoiceFlag : u8 { Paused, Looping, Count };
    ///     EnumFlags<VoiceFlag> flags{VoiceFlag::Looping};  // Looping starts set, Paused clear
    ///     flags[VoiceFlag::Paused] = true;
    ///     if (flags[VoiceFlag::Looping]) { ... }
    ///
    /// Unlike a bit-field, a flag can be read, written and flipped through `operator[]` and `set`/`reset`/`flip`, and the whole set can be
    /// compared, copied, counted (`count`) and tested (`any`/`none`) at once.
    template <typename E>
        requires(std::is_enum_v<E> && requires { E::Count; })
    class EnumFlags {
      public:
        static constexpr usize size = static_cast<usize>(E::Count);
        using Bits = std::bitset<size>;

        /// Every flag clear.
        constexpr EnumFlags() noexcept = default;
        /// Exactly the listed flags set.
        constexpr EnumFlags(std::initializer_list<E> set_flags) noexcept {
            for (const E flag : set_flags) bits_.set(index(flag));
        }

        /// Whether `flag` is set.
        [[nodiscard]] constexpr bool test(E flag) const noexcept { return bits_.test(index(flag)); }
        [[nodiscard]] constexpr bool operator[](E flag) const noexcept { return bits_[index(flag)]; }
        /// A reference-like handle that reads and assigns the flag (`flags[F] = true`).
        [[nodiscard]] typename Bits::reference operator[](E flag) noexcept { return bits_[index(flag)]; }

        /// Sets `flag` to `value`.
        constexpr EnumFlags &set(E flag, bool value = true) noexcept {
            bits_.set(index(flag), value);
            return *this;
        }
        constexpr EnumFlags &reset(E flag) noexcept {
            bits_.reset(index(flag));
            return *this;
        }
        constexpr EnumFlags &flip(E flag) noexcept {
            bits_.flip(index(flag));
            return *this;
        }
        /// Clears every flag.
        constexpr void clear() noexcept { bits_.reset(); }

        [[nodiscard]] constexpr bool any() const noexcept { return bits_.any(); }
        [[nodiscard]] constexpr bool none() const noexcept { return bits_.none(); }
        /// How many flags are set.
        [[nodiscard]] constexpr usize count() const noexcept { return bits_.count(); }

        [[nodiscard]] friend constexpr bool operator==(const EnumFlags &, const EnumFlags &) noexcept = default;

      private:
        [[nodiscard]] static constexpr usize index(E flag) noexcept { return static_cast<usize>(flag); }

        Bits bits_{};
    };

} // namespace SFT::Foundation
