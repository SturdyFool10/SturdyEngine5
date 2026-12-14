#pragma once

// The engine's universal dynamic value: what two pieces of game code written in different languages hand each other.
//
// A script in Lua calls a Rust system, a Go plugin answers a Python script, a C# module publishes an event a Zig module reads: every one of those crosses
// the C ABI as bytes (`sturdy_script_call`, `sturdy_script_send`, `sturdy_script_publish`, host functions). `Value` is the shape of those bytes, so each
// language has a small codec for it instead of every pair of languages inventing its own. It is the engine's equivalent of Godot's `Variant`, kept to
// what every language can build without a dependency: nil, bool, 64-bit integer, 64-bit float, UTF-8 string, byte string, array, and a string-keyed
// ordered map.
//
// Wire format, version 1 (little-endian, no padding, no alignment):
//
//     message := 0xF0 0x53 0x56 0x01  value
//     value   := 0x00                          nil
//              | 0x01 | 0x02                   false | true
//              | 0x03 i64                      integer
//              | 0x04 f64                      float (IEEE-754 bits, so NaN payloads survive)
//              | 0x05 u32 n  n bytes           string (UTF-8, must be valid)
//              | 0x06 u32 n  n bytes           bytes
//              | 0x07 u32 n  value*n           array
//              | 0x08 u32 n  (u32 k  k bytes  value)*n    map (keys are UTF-8, order is preserved)
//
// The four magic bytes can never start valid UTF-8 text, so a receiver can tell an encoded Value from a plain text payload by looking at the first byte
// (`Value::looks_encoded`). A decoder rejects: bad magic or version, an unknown tag, truncated input, trailing bytes, invalid UTF-8, nesting deeper than
// `max_depth`, a map that repeats a key, and a count larger than the bytes that remain (so a hostile 4 GB count costs nothing). `FFI/tests/bindings/value_vectors.txt` is the shared
// test vector list every language's codec is checked against.

#include <Foundation/Types.hpp>

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace SFT::Foundation {

    /// Why a byte string is not a `Value`.
    struct ValueError {
        /// What was wrong, in words.
        std::string message;
        /// Offset into the input where it was noticed.
        usize offset = 0;
    };

    /// A byte string, kept apart from `std::string` so text and binary data do not mix.
    struct ValueBytes {
        std::vector<u8> data;
        friend bool operator==(const ValueBytes &, const ValueBytes &) = default;
    };

    class Value;

    /// What a `Value` can hold.
    enum class ValueKind : u8 { Nil, Bool, Int, Float, String, Bytes, Array, Map };

    /// A dynamically typed value that crosses language boundaries as bytes. Cheap to move, deep-copied on copy.
    class Value {
      public:
        using Array = std::vector<Value>;
        /// Ordered key/value pairs: encoding keeps the order, lookups scan (maps here are small configuration-sized things).
        using Map = std::vector<std::pair<std::string, Value>>;

        /// The first four bytes of every encoded `Value`.
        static constexpr u8 magic[4] = {0xF0, 0x53, 0x56, 0x01};
        /// The deepest nesting `decode` accepts (and `encode` produces without complaint).
        static constexpr u32 max_depth = 64;

        /// Nil.
        Value() = default;
        /// A boolean.
        Value(bool v) : data_(v) {}
        /// An integer; every built-in integer type converts, as a 64-bit signed value.
        Value(int v) : data_(static_cast<i64>(v)) {}
        Value(long v) : data_(static_cast<i64>(v)) {}
        Value(long long v) : data_(static_cast<i64>(v)) {}
        Value(unsigned v) : data_(static_cast<i64>(v)) {}
        /// A float.
        Value(double v) : data_(v) {}
        /// A UTF-8 string. `encode` does not validate; `decode` does.
        Value(std::string v) : data_(std::move(v)) {}
        Value(std::string_view v) : data_(std::string{v}) {}
        Value(const char *v) : data_(std::string{v}) {}
        /// Bytes.
        Value(ValueBytes v) : data_(std::move(v)) {}
        /// An array.
        Value(Array v) : data_(std::move(v)) {}
        /// A map.
        Value(Map v) : data_(std::move(v)) {}

        /// An empty array, to `push` into.
        [[nodiscard]] static Value array() { return Value{Array{}}; }
        /// An empty map, to `set` into.
        [[nodiscard]] static Value map() { return Value{Map{}}; }

        /// What this value holds.
        [[nodiscard]] ValueKind kind() const noexcept { return static_cast<ValueKind>(data_.index()); }
        [[nodiscard]] bool is_nil() const noexcept { return kind() == ValueKind::Nil; }

        /// Typed access: a pointer to the held value, or null when this is another kind. Never converts between kinds.
        [[nodiscard]] const bool *as_bool() const noexcept { return std::get_if<bool>(&data_); }
        [[nodiscard]] const i64 *as_int() const noexcept { return std::get_if<i64>(&data_); }
        [[nodiscard]] const f64 *as_float() const noexcept { return std::get_if<f64>(&data_); }
        [[nodiscard]] const std::string *as_string() const noexcept { return std::get_if<std::string>(&data_); }
        [[nodiscard]] const ValueBytes *as_bytes() const noexcept { return std::get_if<ValueBytes>(&data_); }
        [[nodiscard]] const Array *as_array() const noexcept { return std::get_if<Array>(&data_); }
        [[nodiscard]] const Map *as_map() const noexcept { return std::get_if<Map>(&data_); }
        /// Mutable access for building: null when this is another kind.
        [[nodiscard]] Array *as_array() noexcept { return std::get_if<Array>(&data_); }
        [[nodiscard]] Map *as_map() noexcept { return std::get_if<Map>(&data_); }

        /// A number as a double: integers and floats both convert (the one conversion scripts expect). Empty for every other kind.
        [[nodiscard]] const f64 *number_as_float(f64 &storage) const noexcept;

        /// The value stored under `key` when this is a map and has it; null otherwise. The first match wins.
        [[nodiscard]] const Value *find(std::string_view key) const noexcept;

        /// Appends to an array (turns a nil into an array first). Returns `*this`.
        Value &push(Value item);
        /// Sets `key` in a map (turns a nil into a map first), replacing an existing key in place. Returns `*this`.
        Value &set(std::string key, Value item);

        /// Appends the wire form (magic included) to `out`. Nested deeper than `max_depth` is an error.
        [[nodiscard]] std::expected<void, ValueError> encode_into(std::vector<u8> &out) const;
        /// The wire form (magic included).
        [[nodiscard]] std::expected<std::vector<u8>, ValueError> encode() const;
        /// Parses a whole message; see the header comment for what is rejected.
        [[nodiscard]] static std::expected<Value, ValueError> decode(std::span<const u8> bytes);
        /// True when `bytes` starts with the magic, i.e. is an encoded Value rather than a plain payload.
        [[nodiscard]] static bool looks_encoded(std::span<const u8> bytes) noexcept;
        /// Whether `text` is strict UTF-8 (shortest forms only, no surrogates, nothing above U+10FFFF): what `decode` requires of every string and key, and so what
        /// an interpreter adapter checks to decide between a string and bytes.
        [[nodiscard]] static bool valid_utf8(std::string_view text) noexcept;

        /// The canonical text the cross-language test vectors use: `nil`, `true`, `i:<dec>`, `f:<16 hex digits of the bits>`, `s:<hex of the UTF-8>`,
        /// `b:<hex>`, `[a,b]`, `{<hex of key>:v,...}`. Two values are equal exactly when their canonical text is.
        [[nodiscard]] std::string canonical_text() const;

        friend bool operator==(const Value &a, const Value &b) = default;

      private:
        std::variant<std::monostate, bool, i64, f64, std::string, ValueBytes, Array, Map> data_;
    };

} // namespace SFT::Foundation
