#pragma once

#include <Reflection/ContainerTraits.hpp>
#include <Reflection/TypeInfo.hpp>
#include <Reflection/TypeShape.hpp>

#include <Foundation/Foundation.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <deque>
#include <forward_list>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <variant>
#include <vector>

namespace SFT::Reflection {

    /// How much RAM a value occupies, walked through reflection.
    ///
    /// `inline_bytes` is the object itself (`sizeof`). It sits wherever the object does: on the stack for a local, inside its container's
    /// block for an element. `heap_bytes` is everything the object owns on the heap, counted the way the allocator sizes blocks
    /// (`Foundation::Memory::good_size`), so a vector counts its capacity, not its size, and a string counts its buffer only once it has
    /// outgrown the small-string buffer.
    ///
    /// What is measured, and what is estimated:
    ///  - Exact: `std::string`, `UString`, `std::vector` (capacity), `std::unique_ptr`/`std::shared_ptr` targets, `std::optional`, `std::variant`,
    ///    tuples, arrays, and every field of a type declared with `SFT_REFLECT_TYPE` (and its bases).
    ///  - Estimated from the standard library's node layout: `std::map`/`set`, `std::unordered_map`/`set`, `std::list`, `std::forward_list`,
    ///    `std::deque`. The estimate follows the library the engine is built against.
    ///  - Not followed: raw pointers and references (they do not own), `std::weak_ptr`.
    ///  - A shared object is counted once per walk, however many `shared_ptr`s reach it.
    ///  - A type that is neither one of the above, reflected, nor reports `owned_heap_bytes()` is opaque: its `sizeof` is counted and nothing it
    ///    owns is. `opaque_values` says how many such values the walk met, so a non-zero count means `total()` is a lower bound.
    struct Footprint {
        usize inline_bytes = 0;
        usize heap_bytes = 0;
        usize opaque_values = 0;

        [[nodiscard]] usize total() const noexcept { return inline_bytes + heap_bytes; }
        [[nodiscard]] bool exact() const noexcept { return opaque_values == 0; }

        Footprint &operator+=(const Footprint &other) noexcept {
            inline_bytes += other.inline_bytes;
            heap_bytes += other.heap_bytes;
            opaque_values += other.opaque_values;
            return *this;
        }
    };

    /// A type that owns heap memory the walk cannot see can say so: give it `usize owned_heap_bytes() const noexcept`, returning what it holds on
    /// the heap (not counting itself). `UString` does.
    template <class T>
    concept ReportsOwnedHeap = requires(const T &value) {
        { value.owned_heap_bytes() } -> std::convertible_to<usize>;
    };

    namespace Detail {

        /// State of one walk: the shared objects already counted, and how many values could not be looked into.
        struct FootprintWalk {
            std::unordered_set<const void *> seen;
            usize opaque_values = 0;
        };

        /// The allocator's block for a request of `requested` bytes; nothing for an empty request.
        [[nodiscard]] inline usize heap_block(usize requested) noexcept {
            return requested == 0 ? 0 : Foundation::Memory::good_size(requested);
        }

        [[nodiscard]] constexpr usize round_up(usize value, usize alignment) noexcept {
            return (value + alignment - 1) / alignment * alignment;
        }

        /// An allocation of one node holding `payload` bytes aligned to `alignment`, behind `link_bytes` of the container's own links.
        [[nodiscard]] constexpr usize node_request(usize link_bytes, usize payload, usize alignment) noexcept {
            return round_up(link_bytes, alignment) + payload;
        }

        template <class T>
        struct IsStdBasicString : std::false_type {};
        template <class C, class Tr, class A>
        struct IsStdBasicString<std::basic_string<C, Tr, A>> : std::true_type {};

        template <class T>
        struct IsStdDeque : std::false_type {};
        template <class T, class A>
        struct IsStdDeque<std::deque<T, A>> : std::true_type {};

        template <class T>
        struct IsStdList : std::false_type {};
        template <class T, class A>
        struct IsStdList<std::list<T, A>> : std::true_type {};

        template <class T>
        struct IsStdForwardList : std::false_type {};
        template <class T, class A>
        struct IsStdForwardList<std::forward_list<T, A>> : std::true_type {};

        template <class T>
        struct IsStdBitVector : std::false_type {};
        template <class A>
        struct IsStdBitVector<std::vector<bool, A>> : std::true_type {};

        /// `std::map`, `std::set` and their multi forms: a node-based tree. (`flat_map` has no `node_type`.)
        template <class T>
        concept TreeContainer = requires(const T &container) {
            typename T::key_compare;
            typename T::node_type;
            typename T::value_type;
            container.size();
        } && !requires(const T &container) { container.bucket_count(); };

        template <class T>
        concept HashContainer = requires(const T &container) {
            typename T::value_type;
            container.size();
            container.bucket_count();
        };

        /// Elements a `std::deque` block holds, by the standard library the engine links.
        template <class T>
        [[nodiscard]] constexpr usize deque_block_elements() noexcept {
#if defined(_LIBCPP_VERSION)
            return sizeof(T) < 256 ? 4096 / sizeof(T) : 16;
#elif defined(_MSVC_STL_VERSION)
            return sizeof(T) <= 1 ? 16 : (sizeof(T) <= 2 ? 8 : (sizeof(T) <= 4 ? 4 : (sizeof(T) <= 8 ? 2 : 1)));
#else
            return sizeof(T) < 512 ? 512 / sizeof(T) : 1;
#endif
        }

        template <class T>
        [[nodiscard]] usize heap_of(const T &value, FootprintWalk &walk);

        /// Heap held by the elements of a range, beyond the memory the range's own block already counts.
        template <class Range>
        [[nodiscard]] usize heap_of_elements(const Range &range, FootprintWalk &walk) {
            using Element = std::remove_cvref_t<decltype(*std::begin(range))>;
            if constexpr (std::is_trivially_copyable_v<Element>) {
                return 0;
            } else {
                usize heap = 0;
                for (const auto &element : range) {
                    heap += heap_of(element, walk);
                }
                return heap;
            }
        }

        template <class T>
        [[nodiscard]] usize heap_of_reflected(const T &value, FootprintWalk &walk) {
            usize heap = 0;
            if constexpr (requires { typename TypeTraits<T>::BaseType; }) {
                heap += heap_of(static_cast<const typename TypeTraits<T>::BaseType &>(value), walk);
            }
            if constexpr (requires { typename TypeTraits<T>::SecondaryBaseTypes; }) {
                [&]<class... Bases>(std::type_identity<std::tuple<Bases...>>) {
                    ((heap += heap_of(static_cast<const Bases &>(value), walk)), ...);
                }(std::type_identity<typename TypeTraits<T>::SecondaryBaseTypes>{});
            }
            TypeTraits<T>::for_each_member([&]<auto Member, MemberKind Kind, class... MemberTypeArgs>(std::string_view, auto &&...) {
                if constexpr (Kind == MemberKind::Field) {
                    heap += heap_of(value.*Member, walk);
                }
            });
            return heap;
        }

        /// Heap `value` owns beyond its own `sizeof`.
        template <class T>
        [[nodiscard]] usize heap_of(const T &value, FootprintWalk &walk) {
            using Bare = std::remove_cv_t<T>;
            if constexpr (ReportsOwnedHeap<Bare>) {
                return static_cast<usize>(value.owned_heap_bytes());
            } else if constexpr (std::is_array_v<Bare>) {
                return heap_of_elements(value, walk);
            } else if constexpr (std::is_trivially_copyable_v<Bare>) {
                // A trivially copyable type owns nothing: raw pointers and references do not count.
                return 0;
            } else if constexpr (IsStdBasicString<Bare>::value) {
                // Small strings live inside the object; the data pointer then points into it.
                const auto *data = reinterpret_cast<const std::byte *>(value.data());
                const auto *object = reinterpret_cast<const std::byte *>(&value);
                if (data >= object && data < object + sizeof(Bare)) {
                    return 0;
                }
                return heap_block((value.capacity() + 1) * sizeof(typename Bare::value_type));
            } else if constexpr (IsStdBitVector<Bare>::value) {
                return heap_block((value.capacity() + 7) / 8);
            } else if constexpr (Detail::IsStdVector<Bare>::value) {
                return heap_block(value.capacity() * sizeof(typename Bare::value_type)) + heap_of_elements(value, walk);
            } else if constexpr (Detail::IsStdArray<Bare>::value) {
                return heap_of_elements(value, walk);
            } else if constexpr (IsStdDeque<Bare>::value) {
                using Element = typename Bare::value_type;
                constexpr usize per_block = deque_block_elements<Element>();
                const usize blocks = (value.size() + per_block - 1) / per_block;
                const usize block_bytes = heap_block(per_block * sizeof(Element));
                // The deque's block map holds one pointer per block, with room on both sides.
                return blocks * block_bytes + heap_block(blocks * 2 * sizeof(void *)) + heap_of_elements(value, walk);
            } else if constexpr (IsStdList<Bare>::value) {
                using Element = typename Bare::value_type;
                return value.size() * heap_block(node_request(2 * sizeof(void *), sizeof(Element), alignof(Element))) + heap_of_elements(value, walk);
            } else if constexpr (IsStdForwardList<Bare>::value) {
                using Element = typename Bare::value_type;
                usize count = 0;
                for (auto it = value.begin(); it != value.end(); ++it) {
                    ++count;
                }
                return count * heap_block(node_request(sizeof(void *), sizeof(Element), alignof(Element))) + heap_of_elements(value, walk);
            } else if constexpr (TreeContainer<Bare>) {
                using Element = typename Bare::value_type;
                // Parent, left, right, and a colour word, then the value.
                return value.size() * heap_block(node_request(4 * sizeof(void *), sizeof(Element), alignof(Element))) + heap_of_elements(value, walk);
            } else if constexpr (HashContainer<Bare>) {
                using Element = typename Bare::value_type;
                // A link and a cached hash per node, plus the bucket array.
                return heap_block(value.bucket_count() * sizeof(void *)) +
                       value.size() * heap_block(node_request(2 * sizeof(void *), sizeof(Element), alignof(Element))) + heap_of_elements(value, walk);
            } else if constexpr (Detail::IsStdOptional<Bare>::value) {
                return value.has_value() ? heap_of(*value, walk) : 0;
            } else if constexpr (Detail::IsStdUniquePtr<Bare>::value) {
                using Target = typename Bare::element_type;
                if (value == nullptr) {
                    return 0;
                }
                if constexpr (std::is_array_v<Target>) {
                    // The length is not kept anywhere the walk can read.
                    walk.opaque_values += 1;
                    return heap_block(sizeof(std::remove_extent_t<Target>));
                } else if constexpr (std::is_polymorphic_v<Target>) {
                    // The pointer may hold a derived type larger than `Target`; its size is not recoverable here.
                    walk.opaque_values += 1;
                    return heap_block(sizeof(Target)) + heap_of(*value, walk);
                } else {
                    return heap_block(sizeof(Target)) + heap_of(*value, walk);
                }
            } else if constexpr (Detail::IsStdSharedPtr<Bare>::value) {
                using Target = typename Bare::element_type;
                if constexpr (std::is_array_v<Target>) {
                    return 0;
                } else {
                    if (value == nullptr || !walk.seen.insert(static_cast<const void *>(value.get())).second) {
                        return 0;
                    }
                    if constexpr (std::is_polymorphic_v<Target>) {
                        walk.opaque_values += 1;
                    }
                    // The object plus the control block (a vtable pointer and two counts) in one allocation, as `make_shared` lays them out.
                    return heap_block(sizeof(Target) + 3 * sizeof(void *)) + heap_of(*value, walk);
                }
            } else if constexpr (Detail::IsStdTuple<Bare>::value) {
                return std::apply([&walk](const auto &...elements) { return (usize{0} + ... + heap_of(elements, walk)); }, value);
            } else if constexpr (Detail::IsStdVariant<Bare>::value) {
                if (value.valueless_by_exception()) {
                    return 0;
                }
                return std::visit([&walk](const auto &alternative) { return heap_of(alternative, walk); }, value);
            } else if constexpr (!TypeTraits<Bare>::name.empty()) {
                return heap_of_reflected<Bare>(value, walk);
            } else {
                // Not a type the walk can look into; it counts as its `sizeof` and no more.
                walk.opaque_values += 1;
                return 0;
            }
        }

    } // namespace Detail

    /// The RAM `object` occupies: itself plus everything it owns on the heap. See `Footprint` for what is exact and what is estimated.
    template <class T>
    [[nodiscard]] Footprint footprint_of(const T &object) {
        Detail::FootprintWalk walk;
        Footprint footprint;
        footprint.inline_bytes = sizeof(T);
        footprint.heap_bytes = Detail::heap_of(object, walk);
        footprint.opaque_values = walk.opaque_values;
        return footprint;
    }

    /// The RAM of an object known only by its registered type, `type` being what `TypeRegistry::find` returned for it. A type that was
    /// registered without a footprint function (one built by hand rather than through `SFT_REFLECT_TYPE`) reports its `size` and is marked opaque.
    [[nodiscard]] inline Footprint footprint_of(const TypeInfo &type, const void *object) {
        if (type.footprint != nullptr && object != nullptr) {
            return type.footprint(object);
        }
        return Footprint{.inline_bytes = type.size, .heap_bytes = 0, .opaque_values = 1};
    }

} // namespace SFT::Reflection
