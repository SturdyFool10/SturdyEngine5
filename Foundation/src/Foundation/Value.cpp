#include <Foundation/Value.hpp>

#include <bit>
#include <cstring>
#include <unordered_set>

namespace SFT::Foundation {

    namespace {

        enum Tag : u8 { TagNil = 0, TagFalse = 1, TagTrue = 2, TagInt = 3, TagFloat = 4, TagString = 5, TagBytes = 6, TagArray = 7, TagMap = 8 };

        void put_u32(std::vector<u8> &out, u32 v) {
            for (int i = 0; i < 4; ++i) {
                out.push_back(static_cast<u8>(v >> (8 * i)));
            }
        }

        void put_u64(std::vector<u8> &out, u64 v) {
            for (int i = 0; i < 8; ++i) {
                out.push_back(static_cast<u8>(v >> (8 * i)));
            }
        }

        std::expected<void, ValueError> too_big(const char *what) {
            return std::unexpected(ValueError{std::string{what} + " does not fit the 32-bit length of the wire format", 0});
        }

        std::expected<void, ValueError> encode_value(const Value &value, std::vector<u8> &out, u32 depth) {
            if (depth > Value::max_depth) {
                return std::unexpected(ValueError{"value is nested deeper than Value::max_depth", out.size()});
            }
            switch (value.kind()) {
            case ValueKind::Nil:
                out.push_back(TagNil);
                return {};
            case ValueKind::Bool:
                out.push_back(*value.as_bool() ? TagTrue : TagFalse);
                return {};
            case ValueKind::Int:
                out.push_back(TagInt);
                put_u64(out, static_cast<u64>(*value.as_int()));
                return {};
            case ValueKind::Float:
                out.push_back(TagFloat);
                put_u64(out, std::bit_cast<u64>(*value.as_float()));
                return {};
            case ValueKind::String: {
                const std::string &s = *value.as_string();
                if (s.size() > 0xFFFFFFFFull) {
                    return too_big("a string");
                }
                out.push_back(TagString);
                put_u32(out, static_cast<u32>(s.size()));
                out.insert(out.end(), s.begin(), s.end());
                return {};
            }
            case ValueKind::Bytes: {
                const auto &b = value.as_bytes()->data;
                if (b.size() > 0xFFFFFFFFull) {
                    return too_big("a byte string");
                }
                out.push_back(TagBytes);
                put_u32(out, static_cast<u32>(b.size()));
                out.insert(out.end(), b.begin(), b.end());
                return {};
            }
            case ValueKind::Array: {
                const auto &a = *value.as_array();
                if (a.size() > 0xFFFFFFFFull) {
                    return too_big("an array");
                }
                out.push_back(TagArray);
                put_u32(out, static_cast<u32>(a.size()));
                for (const Value &item : a) {
                    if (auto r = encode_value(item, out, depth + 1); !r) {
                        return r;
                    }
                }
                return {};
            }
            case ValueKind::Map: {
                const auto &m = *value.as_map();
                if (m.size() > 0xFFFFFFFFull) {
                    return too_big("a map");
                }
                {
                    std::unordered_set<std::string_view> seen;
                    for (const auto &entry : m) {
                        if (!seen.insert(entry.first).second) {
                            return std::unexpected(ValueError{"a map has the key twice: " + entry.first, out.size()});
                        }
                    }
                }
                out.push_back(TagMap);
                put_u32(out, static_cast<u32>(m.size()));
                for (const auto &[key, item] : m) {
                    if (key.size() > 0xFFFFFFFFull) {
                        return too_big("a map key");
                    }
                    put_u32(out, static_cast<u32>(key.size()));
                    out.insert(out.end(), key.begin(), key.end());
                    if (auto r = encode_value(item, out, depth + 1); !r) {
                        return r;
                    }
                }
                return {};
            }
            }
            return std::unexpected(ValueError{"unknown value kind", out.size()});
        }

        /// Strict UTF-8: shortest forms only, no surrogates, nothing above U+10FFFF.
        bool valid_utf8(const u8 *p, usize n) {
            usize i = 0;
            while (i < n) {
                const u8 c = p[i];
                if (c < 0x80) {
                    ++i;
                    continue;
                }
                usize extra;
                u32 code;
                u32 minimum;
                if ((c & 0xE0) == 0xC0) {
                    extra = 1; code = c & 0x1F; minimum = 0x80;
                } else if ((c & 0xF0) == 0xE0) {
                    extra = 2; code = c & 0x0F; minimum = 0x800;
                } else if ((c & 0xF8) == 0xF0) {
                    extra = 3; code = c & 0x07; minimum = 0x10000;
                } else {
                    return false;
                }
                if (i + extra >= n) { // the last continuation byte must exist
                    return false;
                }
                for (usize k = 1; k <= extra; ++k) {
                    if ((p[i + k] & 0xC0) != 0x80) {
                        return false;
                    }
                    code = (code << 6) | (p[i + k] & 0x3F);
                }
                if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
                    return false;
                }
                i += extra + 1;
            }
            return true;
        }

        class Reader {
          public:
            explicit Reader(std::span<const u8> bytes) : bytes_(bytes) {}

            [[nodiscard]] usize remaining() const noexcept { return bytes_.size() - pos_; }
            [[nodiscard]] usize position() const noexcept { return pos_; }

            std::unexpected<ValueError> fail(std::string message) const { return std::unexpected(ValueError{std::move(message), pos_}); }

            std::expected<u8, ValueError> u8_() {
                if (remaining() < 1) {
                    return fail("input ends inside a value");
                }
                return bytes_[pos_++];
            }

            std::expected<u32, ValueError> u32_() {
                if (remaining() < 4) {
                    return fail("input ends inside a length");
                }
                u32 v = 0;
                for (int i = 0; i < 4; ++i) {
                    v |= static_cast<u32>(bytes_[pos_ + i]) << (8 * i);
                }
                pos_ += 4;
                return v;
            }

            std::expected<u64, ValueError> u64_() {
                if (remaining() < 8) {
                    return fail("input ends inside a number");
                }
                u64 v = 0;
                for (int i = 0; i < 8; ++i) {
                    v |= static_cast<u64>(bytes_[pos_ + i]) << (8 * i);
                }
                pos_ += 8;
                return v;
            }

            std::expected<std::span<const u8>, ValueError> take(u32 n) {
                if (remaining() < n) {
                    return fail("a length runs past the end of the input");
                }
                const auto view = bytes_.subspan(pos_, n);
                pos_ += n;
                return view;
            }

          private:
            std::span<const u8> bytes_;
            usize pos_ = 0;
        };

        std::expected<std::string, ValueError> read_text(Reader &r) {
            const auto length = r.u32_();
            if (!length) {
                return std::unexpected(length.error());
            }
            const usize start = r.position();
            const auto view = r.take(*length);
            if (!view) {
                return std::unexpected(view.error());
            }
            if (!valid_utf8(view->data(), view->size())) {
                return std::unexpected(ValueError{"a string is not valid UTF-8", start});
            }
            return std::string{reinterpret_cast<const char *>(view->data()), view->size()};
        }

        std::expected<Value, ValueError> decode_value(Reader &r, u32 depth) {
            if (depth > Value::max_depth) {
                return r.fail("value is nested deeper than Value::max_depth");
            }
            const auto tag = r.u8_();
            if (!tag) {
                return std::unexpected(tag.error());
            }
            switch (*tag) {
            case TagNil:
                return Value{};
            case TagFalse:
                return Value{false};
            case TagTrue:
                return Value{true};
            case TagInt: {
                const auto v = r.u64_();
                if (!v) {
                    return std::unexpected(v.error());
                }
                return Value{static_cast<long long>(static_cast<i64>(*v))};
            }
            case TagFloat: {
                const auto v = r.u64_();
                if (!v) {
                    return std::unexpected(v.error());
                }
                return Value{std::bit_cast<f64>(*v)};
            }
            case TagString: {
                auto s = read_text(r);
                if (!s) {
                    return std::unexpected(s.error());
                }
                return Value{std::move(*s)};
            }
            case TagBytes: {
                const auto length = r.u32_();
                if (!length) {
                    return std::unexpected(length.error());
                }
                const auto view = r.take(*length);
                if (!view) {
                    return std::unexpected(view.error());
                }
                return Value{ValueBytes{std::vector<u8>(view->begin(), view->end())}};
            }
            case TagArray: {
                const auto count = r.u32_();
                if (!count) {
                    return std::unexpected(count.error());
                }
                if (*count > r.remaining()) { // every element takes at least one byte
                    return r.fail("an array count is larger than the input that remains");
                }
                Value::Array items;
                items.reserve(*count);
                for (u32 i = 0; i < *count; ++i) {
                    auto item = decode_value(r, depth + 1);
                    if (!item) {
                        return item;
                    }
                    items.push_back(std::move(*item));
                }
                return Value{std::move(items)};
            }
            case TagMap: {
                const auto count = r.u32_();
                if (!count) {
                    return std::unexpected(count.error());
                }
                if (static_cast<u64>(*count) * 5 > r.remaining()) { // key length (4) + value (1) at the very least
                    return r.fail("a map count is larger than the input that remains");
                }
                Value::Map entries;
                entries.reserve(*count);
                std::unordered_set<std::string> seen;
                seen.reserve(*count);
                for (u32 i = 0; i < *count; ++i) {
                    const usize key_offset = r.position();
                    auto key = read_text(r);
                    if (!key) {
                        return std::unexpected(key.error());
                    }
                    if (!seen.insert(*key).second) {
                        return std::unexpected(ValueError{"a map has the key twice", key_offset});
                    }
                    auto item = decode_value(r, depth + 1);
                    if (!item) {
                        return item;
                    }
                    entries.emplace_back(std::move(*key), std::move(*item));
                }
                return Value{std::move(entries)};
            }
            default:
                return r.fail("unknown value tag " + std::to_string(*tag));
            }
        }

        void hex_into(std::string &out, const u8 *p, usize n) {
            constexpr char digits[] = "0123456789abcdef";
            for (usize i = 0; i < n; ++i) {
                out.push_back(digits[p[i] >> 4]);
                out.push_back(digits[p[i] & 15]);
            }
        }

        void text_into(const Value &v, std::string &out) {
            switch (v.kind()) {
            case ValueKind::Nil:
                out += "nil";
                break;
            case ValueKind::Bool:
                out += *v.as_bool() ? "true" : "false";
                break;
            case ValueKind::Int:
                out += "i:" + std::to_string(*v.as_int());
                break;
            case ValueKind::Float: {
                const u64 bits = std::bit_cast<u64>(*v.as_float());
                u8 raw[8];
                for (int i = 0; i < 8; ++i) {
                    raw[i] = static_cast<u8>(bits >> (56 - 8 * i));
                }
                out += "f:";
                hex_into(out, raw, 8);
                break;
            }
            case ValueKind::String:
                out += "s:";
                hex_into(out, reinterpret_cast<const u8 *>(v.as_string()->data()), v.as_string()->size());
                break;
            case ValueKind::Bytes:
                out += "b:";
                hex_into(out, v.as_bytes()->data.data(), v.as_bytes()->data.size());
                break;
            case ValueKind::Array: {
                out += '[';
                bool first = true;
                for (const Value &item : *v.as_array()) {
                    if (!first) {
                        out += ',';
                    }
                    first = false;
                    text_into(item, out);
                }
                out += ']';
                break;
            }
            case ValueKind::Map: {
                out += '{';
                bool first = true;
                for (const auto &[key, item] : *v.as_map()) {
                    if (!first) {
                        out += ',';
                    }
                    first = false;
                    hex_into(out, reinterpret_cast<const u8 *>(key.data()), key.size());
                    out += ':';
                    text_into(item, out);
                }
                out += '}';
                break;
            }
            }
        }

    } // namespace

    const f64 *Value::number_as_float(f64 &storage) const noexcept {
        if (const f64 *f = as_float()) {
            return f;
        }
        if (const i64 *i = as_int()) {
            storage = static_cast<f64>(*i);
            return &storage;
        }
        return nullptr;
    }

    const Value *Value::find(std::string_view key) const noexcept {
        if (const Map *m = as_map()) {
            for (const auto &entry : *m) {
                if (entry.first == key) {
                    return &entry.second;
                }
            }
        }
        return nullptr;
    }

    Value &Value::push(Value item) {
        if (is_nil()) {
            data_ = Array{};
        }
        if (Array *a = as_array()) {
            a->push_back(std::move(item));
        }
        return *this;
    }

    Value &Value::set(std::string key, Value item) {
        if (is_nil()) {
            data_ = Map{};
        }
        if (Map *m = as_map()) {
            for (auto &entry : *m) {
                if (entry.first == key) {
                    entry.second = std::move(item);
                    return *this;
                }
            }
            m->emplace_back(std::move(key), std::move(item));
        }
        return *this;
    }

    std::expected<void, ValueError> Value::encode_into(std::vector<u8> &out) const {
        const usize start = out.size();
        out.insert(out.end(), std::begin(magic), std::end(magic));
        auto result = encode_value(*this, out, 0);
        if (!result) {
            out.resize(start); // leave the caller's buffer as it was
        }
        return result;
    }

    std::expected<std::vector<u8>, ValueError> Value::encode() const {
        std::vector<u8> out;
        if (auto r = encode_into(out); !r) {
            return std::unexpected(r.error());
        }
        return out;
    }

    bool Value::valid_utf8(std::string_view text) noexcept {
        return SFT::Foundation::valid_utf8(reinterpret_cast<const u8 *>(text.data()), text.size());
    }

    bool Value::looks_encoded(std::span<const u8> bytes) noexcept {
        return !bytes.empty() && bytes[0] == magic[0];
    }

    std::expected<Value, ValueError> Value::decode(std::span<const u8> bytes) {
        if (bytes.size() < 4 || std::memcmp(bytes.data(), magic, 3) != 0) {
            return std::unexpected(ValueError{"not an encoded Value (bad magic)", 0});
        }
        if (bytes[3] != magic[3]) {
            return std::unexpected(ValueError{"unsupported Value wire version " + std::to_string(bytes[3]), 3});
        }
        Reader reader{bytes.subspan(4)};
        auto value = decode_value(reader, 0);
        if (!value) {
            value.error().offset += 4;
            return value;
        }
        if (reader.remaining() != 0) {
            return std::unexpected(ValueError{"bytes follow the value", 4 + reader.position()});
        }
        return value;
    }

    std::string Value::canonical_text() const {
        std::string out;
        text_into(*this, out);
        return out;
    }

} // namespace SFT::Foundation
