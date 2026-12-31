#include <Foundation/UText.hpp>

#include <Foundation/Math.hpp>
#include <Foundation/Utils.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace SFT::Foundation {

    namespace {

        constexpr std::string_view kReplacement = "\xEF\xBF\xBD";

        /// Byte length of the scalar starting with `lead` (assuming valid text).
        [[nodiscard]] constexpr usize sequence_length(unsigned char lead) noexcept {
            return lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        }

        /// The scalar at `text[at]` (valid text), and its length in `length`.
        [[nodiscard]] char32_t decode_at(std::string_view text, usize at, usize &length) noexcept {
            const auto byte = [&](usize i) { return static_cast<unsigned char>(text[at + i]); };
            length = sequence_length(byte(0));
            switch (length) {
            case 1:
                return byte(0);
            case 2:
                return static_cast<char32_t>(((byte(0) & 0x1Fu) << 6) | (byte(1) & 0x3Fu));
            case 3:
                return static_cast<char32_t>(((byte(0) & 0x0Fu) << 12) | ((byte(1) & 0x3Fu) << 6) | (byte(2) & 0x3Fu));
            default:
                return static_cast<char32_t>(((byte(0) & 0x07u) << 18) | ((byte(1) & 0x3Fu) << 12) | ((byte(2) & 0x3Fu) << 6) | (byte(3) & 0x3Fu));
            }
        }

        [[nodiscard]] constexpr bool is_scalar_value(char32_t c) noexcept {
            return c <= 0x10FFFF && !(c >= 0xD800 && c <= 0xDFFF);
        }

        void put_scalar(std::string &out, char32_t c) {
            if (c < 0x80) {
                out.push_back(static_cast<char>(c));
            } else if (c < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (c >> 6)));
                out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
            } else if (c < 0x10000) {
                out.push_back(static_cast<char>(0xE0 | (c >> 12)));
                out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (c >> 18)));
                out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
            }
        }

        void put_checked(std::string &out, char32_t c) {
            if (c == 0 || !is_scalar_value(c))
                throw std::invalid_argument{"not a Unicode scalar value (or NUL, which UString does not hold)"};
            put_scalar(out, c);
        }

        /// Length of the well-formed sequence at `text[at]`, or 0 if the bytes there are not one (or are NUL, which `UString` rejects).
        [[nodiscard]] usize valid_sequence_at(std::string_view text, usize at) noexcept {
            const auto byte = [&](usize i) { return static_cast<unsigned char>(text[at + i]); };
            const usize left = text.size() - at;
            const unsigned char lead = byte(0);
            if (lead == 0)
                return 0;
            if (lead < 0x80)
                return 1;
            const auto cont = [&](usize i) { return (byte(i) & 0xC0u) == 0x80u; };
            if (lead >= 0xC2 && lead <= 0xDF)
                return (left >= 2 && cont(1)) ? 2 : 0;
            if (lead >= 0xE0 && lead <= 0xEF) {
                if (left < 3 || !cont(1) || !cont(2))
                    return 0;
                if (lead == 0xE0 && byte(1) < 0xA0)
                    return 0; // overlong
                if (lead == 0xED && byte(1) >= 0xA0)
                    return 0; // surrogate
                return 3;
            }
            if (lead >= 0xF0 && lead <= 0xF4) {
                if (left < 4 || !cont(1) || !cont(2) || !cont(3))
                    return 0;
                if (lead == 0xF0 && byte(1) < 0x90)
                    return 0; // overlong
                if (lead == 0xF4 && byte(1) >= 0x90)
                    return 0; // above U+10FFFF
                return 4;
            }
            return 0;
        }

        /// Start of the scalar that ends at `end` (valid text, `end > 0`).
        [[nodiscard]] usize scalar_start_before(std::string_view text, usize end) noexcept {
            usize i = end - 1;
            while (i > 0 && (static_cast<unsigned char>(text[i]) & 0xC0u) == 0x80u)
                --i;
            return i;
        }

        /// Byte offset of scalar number `n` (text end if there are fewer).
        [[nodiscard]] usize byte_offset_of_scalar(std::string_view text, usize n) noexcept {
            usize at = 0;
            while (n > 0 && at < text.size()) {
                at += sequence_length(static_cast<unsigned char>(text[at]));
                --n;
            }
            return at;
        }

        [[nodiscard]] UString make(std::string_view bytes) {
            return UString{bytes};
        }

        // ---- case tables (simple one-to-one mappings) ----

        [[nodiscard]] constexpr bool in(char32_t c, char32_t lo, char32_t hi) noexcept {
            return c >= lo && c <= hi;
        }

        [[nodiscard]] char32_t simple_lower(char32_t c) noexcept {
            if (c < 0x80)
                return in(c, U'A', U'Z') ? c + 32 : c;
            if (in(c, 0xC0, 0xDE))
                return c == 0xD7 ? c : c + 0x20;
            if (in(c, 0x100, 0x137))
                return c == 0x130 ? U'i' : ((c & 1) == 0 ? c + 1 : c);
            if (in(c, 0x139, 0x148))
                return (c & 1) != 0 ? c + 1 : c;
            if (in(c, 0x14A, 0x177))
                return (c & 1) == 0 ? c + 1 : c;
            if (c == 0x178)
                return 0xFF;
            if (in(c, 0x179, 0x17E))
                return (c & 1) != 0 ? c + 1 : c;
            if (c == 0x386)
                return 0x3AC;
            if (in(c, 0x388, 0x38A))
                return c + 0x25;
            if (c == 0x38C)
                return 0x3CC;
            if (c == 0x38E || c == 0x38F)
                return c + 0x3F;
            if (in(c, 0x391, 0x3A1) || in(c, 0x3A3, 0x3AB))
                return c + 0x20;
            if (in(c, 0x400, 0x40F))
                return c + 0x50;
            if (in(c, 0x410, 0x42F))
                return c + 0x20;
            if (in(c, 0x460, 0x481) || in(c, 0x48A, 0x4BF) || in(c, 0x4D0, 0x52F))
                return (c & 1) == 0 ? c + 1 : c;
            if (c == 0x4C0)
                return 0x4CF;
            if (in(c, 0x4C1, 0x4CE))
                return (c & 1) != 0 ? c + 1 : c;
            if (in(c, 0x531, 0x556))
                return c + 0x30;
            if (c == 0x1E9E)
                return 0xDF;
            if (in(c, 0x1E00, 0x1E95) || in(c, 0x1EA0, 0x1EFF))
                return (c & 1) == 0 ? c + 1 : c;
            if (in(c, 0x2160, 0x216F))
                return c + 0x10;
            if (in(c, 0x24B6, 0x24CF))
                return c + 0x1A;
            if (in(c, 0xFF21, 0xFF3A))
                return c + 0x20;
            return c;
        }

        [[nodiscard]] char32_t simple_upper(char32_t c) noexcept {
            if (c < 0x80)
                return in(c, U'a', U'z') ? c - 32 : c;
            if (c == 0xB5)
                return 0x39C;
            if (in(c, 0xE0, 0xFE))
                return c == 0xF7 ? c : c - 0x20;
            if (c == 0xFF)
                return 0x178;
            if (c == 0x131)
                return U'I';
            if (in(c, 0x100, 0x137))
                return (c & 1) != 0 ? c - 1 : c;
            if (in(c, 0x139, 0x148))
                return (c & 1) == 0 ? c - 1 : c;
            if (in(c, 0x14A, 0x177))
                return (c & 1) != 0 ? c - 1 : c;
            if (in(c, 0x179, 0x17E))
                return (c & 1) == 0 ? c - 1 : c;
            if (c == 0x17F)
                return U'S';
            if (c == 0x3AC)
                return 0x386;
            if (in(c, 0x3AD, 0x3AF))
                return c - 0x25;
            if (c == 0x3C2)
                return 0x3A3;
            if (c == 0x3CC)
                return 0x38C;
            if (c == 0x3CD || c == 0x3CE)
                return c - 0x3F;
            if (in(c, 0x3B1, 0x3C1) || in(c, 0x3C3, 0x3CB))
                return c - 0x20;
            if (in(c, 0x450, 0x45F))
                return c - 0x50;
            if (in(c, 0x430, 0x44F))
                return c - 0x20;
            if (in(c, 0x460, 0x481) || in(c, 0x48A, 0x4BF) || in(c, 0x4D0, 0x52F))
                return (c & 1) != 0 ? c - 1 : c;
            if (c == 0x4CF)
                return 0x4C0;
            if (in(c, 0x4C1, 0x4CE))
                return (c & 1) == 0 ? c - 1 : c;
            if (in(c, 0x561, 0x586))
                return c - 0x30;
            if (in(c, 0x1E00, 0x1E95) || in(c, 0x1EA0, 0x1EFF))
                return (c & 1) != 0 ? c - 1 : c;
            if (in(c, 0x2170, 0x217F))
                return c - 0x10;
            if (in(c, 0x24D0, 0x24E9))
                return c - 0x1A;
            if (in(c, 0xFF41, 0xFF5A))
                return c - 0x20;
            return c;
        }

        template <class Map>
        [[nodiscard]] UString map_scalars(std::string_view text, Map map) {
            std::string out;
            out.reserve(text.size());
            for (usize at = 0; at < text.size();) {
                usize length = 0;
                const char32_t scalar = decode_at(text, at, length);
                put_scalar(out, map(scalar));
                at += length;
            }
            return make(out);
        }

    } // namespace

    // ---------------------------------------------------------------------------------------------------------------------------------------

    namespace Detail {

        void require_utf8(std::string_view text) {
            if (!UString::is_valid_utf8(text))
                throw std::invalid_argument{"text is not valid UTF-8"};
        }

        UString finish_text(std::string &&produced) {
            if (std::optional<UString> text = UString::try_from_utf8(std::string_view{produced}))
                return std::move(*text);
            return from_utf8_lossy(std::string_view{produced});
        }

        void append_text(UString &out, std::string &&produced) {
            out.append(finish_text(std::move(produced)));
        }

        UString lower_impl(std::string_view text) {
            return map_scalars(text, simple_lower);
        }
        UString upper_impl(std::string_view text) {
            return map_scalars(text, simple_upper);
        }
        UString ascii_lower_impl(std::string_view text) {
            std::string out{text};
            for (char &c : out)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c + 32);
            return make(out);
        }
        UString ascii_upper_impl(std::string_view text) {
            std::string out{text};
            for (char &c : out)
                if (c >= 'a' && c <= 'z')
                    c = static_cast<char>(c - 32);
            return make(out);
        }

        int compare_icase_impl(std::string_view a, std::string_view b) {
            usize i = 0;
            usize j = 0;
            while (i < a.size() && j < b.size()) {
                usize la = 0;
                usize lb = 0;
                const char32_t x = simple_lower(decode_at(a, i, la));
                const char32_t y = simple_lower(decode_at(b, j, lb));
                if (x != y)
                    return x < y ? -1 : 1;
                i += la;
                j += lb;
            }
            if (i < a.size())
                return 1;
            return j < b.size() ? -1 : 0;
        }

        std::string_view trim_impl(std::string_view text, int mode) {
            usize begin = 0;
            usize end = text.size();
            if (mode == 0 || mode == 1) {
                while (begin < end) {
                    usize length = 0;
                    if (!is_whitespace(decode_at(text, begin, length)))
                        break;
                    begin += length;
                }
            }
            if (mode == 0 || mode == 2) {
                while (end > begin) {
                    const usize start = scalar_start_before(text, end);
                    usize length = 0;
                    if (!is_whitespace(decode_at(text, start, length)))
                        break;
                    end = start;
                }
            }
            return text.substr(begin, end - begin);
        }

        std::string_view trim_chars_impl(std::string_view text, std::string_view chars, int mode) {
            std::u32string set;
            for (usize at = 0; at < chars.size();) {
                usize length = 0;
                set.push_back(decode_at(chars, at, length));
                at += length;
            }
            const auto listed = [&](char32_t c) { return set.find(c) != std::u32string::npos; };
            usize begin = 0;
            usize end = text.size();
            if (mode == 0 || mode == 1) {
                while (begin < end) {
                    usize length = 0;
                    if (!listed(decode_at(text, begin, length)))
                        break;
                    begin += length;
                }
            }
            if (mode == 0 || mode == 2) {
                while (end > begin) {
                    const usize start = scalar_start_before(text, end);
                    usize length = 0;
                    if (!listed(decode_at(text, start, length)))
                        break;
                    end = start;
                }
            }
            return text.substr(begin, end - begin);
        }

        std::vector<UString> split_impl(std::string_view text, std::string_view delimiter, usize max_pieces, bool skip_empty) {
            std::vector<UString> pieces;
            const auto push = [&](std::string_view piece) {
                if (!(skip_empty && piece.empty()))
                    pieces.push_back(make(piece));
            };
            if (delimiter.empty()) {
                for (usize at = 0; at < text.size();) {
                    if (max_pieces != 0 && pieces.size() + 1 == max_pieces) {
                        push(text.substr(at));
                        break;
                    }
                    usize length = 0;
                    (void)decode_at(text, at, length);
                    push(text.substr(at, length));
                    at += length;
                }
                return pieces;
            }
            usize start = 0;
            while (true) {
                if (max_pieces != 0 && pieces.size() + 1 == max_pieces) {
                    push(text.substr(start));
                    break;
                }
                const usize at = text.find(delimiter, start);
                if (at == std::string_view::npos) {
                    push(text.substr(start));
                    break;
                }
                push(text.substr(start, at - start));
                start = at + delimiter.size();
            }
            return pieces;
        }

        std::vector<UString> split_whitespace_impl(std::string_view text) {
            std::vector<UString> pieces;
            usize start = std::string_view::npos;
            for (usize at = 0; at < text.size();) {
                usize length = 0;
                const bool space = is_whitespace(decode_at(text, at, length));
                if (space) {
                    if (start != std::string_view::npos) {
                        pieces.push_back(make(text.substr(start, at - start)));
                        start = std::string_view::npos;
                    }
                } else if (start == std::string_view::npos) {
                    start = at;
                }
                at += length;
            }
            if (start != std::string_view::npos)
                pieces.push_back(make(text.substr(start)));
            return pieces;
        }

        std::vector<UString> lines_impl(std::string_view text) {
            std::vector<UString> lines;
            usize start = 0;
            usize at = 0;
            while (at < text.size()) {
                if (text[at] == '\n' || text[at] == '\r') {
                    lines.push_back(make(text.substr(start, at - start)));
                    if (text[at] == '\r' && at + 1 < text.size() && text[at + 1] == '\n')
                        ++at;
                    ++at;
                    start = at;
                } else {
                    ++at;
                }
            }
            if (start < text.size())
                lines.push_back(make(text.substr(start)));
            return lines;
        }

        UString pad_impl(std::string_view text, usize width, char32_t fill, int mode) {
            std::string filler;
            put_checked(filler, fill);
            const usize have = scalar_count_impl(text);
            if (have >= width)
                return make(text);
            const usize total = width - have;
            const usize left = mode == 0 ? total : mode == 1 ? 0 : total / 2;
            const usize right = total - left;
            std::string out;
            out.reserve(text.size() + total * filler.size());
            for (usize i = 0; i < left; ++i)
                out.append(filler);
            out.append(text);
            for (usize i = 0; i < right; ++i)
                out.append(filler);
            return make(out);
        }

        UString truncate_impl(std::string_view text, usize max_scalars, std::string_view ellipsis) {
            const usize have = scalar_count_impl(text);
            if (have <= max_scalars)
                return make(text);
            const usize ellipsis_size = scalar_count_impl(ellipsis);
            if (max_scalars <= ellipsis_size)
                return make(ellipsis.substr(0, byte_offset_of_scalar(ellipsis, max_scalars)));
            std::string out{text.substr(0, byte_offset_of_scalar(text, max_scalars - ellipsis_size))};
            out.append(ellipsis);
            return make(out);
        }

        UString replace_impl(std::string_view text, std::string_view from, std::string_view to, usize max_count) {
            if (from.empty())
                throw std::invalid_argument{"replaced: the text to replace is empty"};
            std::string out;
            usize start = 0;
            usize done = 0;
            while (max_count == 0 || done < max_count) {
                const usize at = text.find(from, start);
                if (at == std::string_view::npos)
                    break;
                out.append(text.substr(start, at - start));
                out.append(to);
                start = at + from.size();
                ++done;
            }
            out.append(text.substr(start));
            return make(out);
        }

        UString reverse_impl(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (usize end = text.size(); end > 0;) {
                const usize start = scalar_start_before(text, end);
                out.append(text.substr(start, end - start));
                end = start;
            }
            return make(out);
        }

        usize count_impl(std::string_view text, std::string_view needle) {
            if (needle.empty())
                return 0;
            usize count = 0;
            for (usize at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size()))
                ++count;
            return count;
        }

        usize scalar_count_impl(std::string_view text) {
            usize count = 0;
            for (const char c : text)
                if ((static_cast<unsigned char>(c) & 0xC0u) != 0x80u)
                    ++count;
            return count;
        }

    } // namespace Detail

    // ---------------------------------------------------------------------------------------------------------------------------------------

    bool is_whitespace(char32_t c) noexcept {
        return in(c, 0x09, 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || in(c, 0x2000, 0x200A) || c == 0x2028 || c == 0x2029 ||
               c == 0x202F || c == 0x205F || c == 0x3000;
    }

    char32_t to_lower(char32_t c) noexcept {
        return simple_lower(c);
    }

    char32_t to_upper(char32_t c) noexcept {
        return simple_upper(c);
    }

    UString uvformat(std::string_view format, std::format_args args) {
        return Detail::finish_text(std::vformat(format, args));
    }

    // ---- numbers to text ----

    namespace {

        template <class U>
        [[nodiscard]] std::string wide_digits(U magnitude, int base) {
            if (base < 2 || base > 36)
                throw std::invalid_argument{"to_ustring: the base must be 2..36"};
            if (magnitude == U{})
                return "0";
            std::string reversed;
            const U divisor{static_cast<u64>(base)};
            while (magnitude != U{}) {
                const U digit = magnitude % divisor;
                const unsigned d = static_cast<unsigned>(static_cast<u64>(digit));
                reversed.push_back(static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10)));
                magnitude = magnitude / divisor;
            }
            std::ranges::reverse(reversed);
            return reversed;
        }

    } // namespace

    UString to_ustring(u128 value, int base) {
        return make(wide_digits(value, base));
    }

    UString to_ustring(i128 value, int base) {
        if (value >= 0)
            return make(wide_digits(static_cast<u128>(value), base));
        return make("-" + wide_digits(u128{0} - static_cast<u128>(value), base));
    }

    UString to_ustring(const u256 &value, int base) {
        return make(wide_digits(value, base));
    }

    UString to_ustring(const i256 &value, int base) {
        if (!static_cast<bool>(value.bits.hi >> 127))
            return make(wide_digits(value.bits, base));
        return make("-" + wide_digits(-value.bits, base));
    }

    UString to_ustring(f32 value) {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
        return make(std::string_view{buffer, static_cast<usize>(result.ptr - buffer)});
    }

    UString to_ustring(f64 value) {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
        return make(std::string_view{buffer, static_cast<usize>(result.ptr - buffer)});
    }

    UString to_ustring(f16 value) {
        if (!isfinite(value) || static_cast<f32>(value) == 0.0f)
            return to_ustring(static_cast<f32>(value));
        // The fewest decimals that read back as the same half (the f32 shortest text would print 0.1 as 0.0999755859375).
        const f64 exact = static_cast<f64>(value);
        char buffer[96];
        for (int decimals = 0; decimals <= 30; ++decimals) {
            const auto result = std::to_chars(buffer, buffer + sizeof buffer, exact, std::chars_format::fixed, decimals);
            f64 back = 0;
            std::from_chars(buffer, result.ptr, back);
            if (f16{back}.bits() == value.bits())
                return make(std::string_view{buffer, static_cast<usize>(result.ptr - buffer)});
        }
        return to_ustring(exact);
    }

    UString to_ustring(f128 value) {
        return make(to_string(value));
    }

    UString to_ustring(const f256 &value) {
        return make(to_string(value));
    }

    UString to_ustring(f64 value, std::chars_format format, int precision) {
        std::string buffer(1600, '\0');
        const auto result = precision < 0 ? std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, format)
                                          : std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, format, precision);
        if (result.ec != std::errc{})
            throw std::length_error{"to_ustring: the number needs more than 1600 characters"};
        buffer.resize(static_cast<usize>(result.ptr - buffer.data()));
        return make(buffer);
    }

    UString to_ustring(char32_t scalar) {
        std::string bytes;
        put_checked(bytes, scalar);
        return make(bytes);
    }

    UString human_readable_time_ustring(f64 seconds) {
        return Detail::finish_text(human_readable_time(seconds));
    }

    // ---- bytes to text ----

    UString from_utf8_lossy(std::string_view bytes) {
        std::string out;
        out.reserve(bytes.size());
        for (usize at = 0; at < bytes.size();) {
            const usize length = valid_sequence_at(bytes, at);
            if (length == 0) {
                out.append(kReplacement);
                ++at;
            } else {
                out.append(bytes.substr(at, length));
                at += length;
            }
        }
        return make(out);
    }

    UString from_utf8_lossy(std::u8string_view bytes) {
        return from_utf8_lossy(std::string_view{reinterpret_cast<const char *>(bytes.data()), bytes.size()});
    }

    namespace {
        [[nodiscard]] std::optional<std::string> read_all(const std::filesystem::path &path) {
            std::ifstream file{path, std::ios::binary};
            if (!file)
                return std::nullopt;
            std::string bytes{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
            if (file.bad())
                return std::nullopt;
            if (bytes.starts_with("\xEF\xBB\xBF"))
                bytes.erase(0, 3);
            return bytes;
        }
    } // namespace

    std::optional<UString> read_file_to_ustring(const std::filesystem::path &path) {
        std::optional<std::string> bytes = read_all(path);
        if (!bytes)
            return std::nullopt;
        return UString::try_from_utf8(std::string_view{*bytes});
    }

    std::optional<UString> read_file_to_ustring_lossy(const std::filesystem::path &path) {
        std::optional<std::string> bytes = read_all(path);
        if (!bytes)
            return std::nullopt;
        return from_utf8_lossy(std::string_view{*bytes});
    }

    // ---- text to numbers ----

    namespace {

        [[nodiscard]] int digit_value(char c) noexcept {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'z')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'Z')
                return c - 'A' + 10;
            return 99;
        }

        template <class T>
        inline constexpr bool is_signed_number = std::is_signed_v<T> || std::same_as<T, i128> || std::same_as<T, i256>;

        template <class T, class A>
        [[nodiscard]] T from_magnitude(A magnitude, bool negative) {
            if constexpr (std::same_as<T, u256>) {
                return magnitude;
            } else if constexpr (std::same_as<T, i256>) {
                return i256::from_bits(negative ? -magnitude : magnitude);
            } else if constexpr (std::same_as<T, u128>) {
                return static_cast<u128>(magnitude);
            } else if constexpr (std::same_as<T, i128>) {
                return static_cast<i128>(static_cast<u128>(negative ? -magnitude : magnitude));
            } else {
                const A signed_magnitude = negative ? static_cast<A>(A{0} - magnitude) : magnitude;
                return static_cast<T>(signed_magnitude);
            }
        }

        template <class T>
        [[nodiscard]] std::expected<ParsedPrefix<T>, ParseError> parse_integer(std::string_view text, int base) {
            using A = std::conditional_t<(sizeof(T) <= 8), u64, u256>;
            if (base != 0 && (base < 2 || base > 36))
                return std::unexpected{ParseError::InvalidBase};
            if (text.empty())
                return std::unexpected{ParseError::Empty};
            usize i = 0;
            bool negative = false;
            if (text[0] == '-' || text[0] == '+') {
                negative = text[0] == '-';
                ++i;
                if (negative && !is_signed_number<T>)
                    return std::unexpected{ParseError::InvalidDigit};
            }
            const auto prefixed = [&](char lower, int prefixed_base) {
                return i + 2 < text.size() && text[i] == '0' && (text[i + 1] == lower || text[i + 1] == lower - 32) &&
                       digit_value(text[i + 2]) < prefixed_base;
            };
            int radix = base;
            if ((base == 0 || base == 16) && prefixed('x', 16)) {
                radix = 16;
                i += 2;
            } else if ((base == 0 || base == 2) && prefixed('b', 2)) {
                radix = 2;
                i += 2;
            } else if ((base == 0 || base == 8) && prefixed('o', 8)) {
                radix = 8;
                i += 2;
            } else if (base == 0) {
                radix = 10;
            }

            const A all = static_cast<A>(~A{0}) >> static_cast<unsigned>(sizeof(A) * 8 - sizeof(T) * 8);
            const A positive_limit = is_signed_number<T> ? static_cast<A>(all >> 1u) : all;
            const A limit = negative ? static_cast<A>(positive_limit + A{1}) : positive_limit;
            const A divisor{static_cast<u64>(radix)};

            A magnitude{0};
            const usize first_digit = i;
            bool overflow = false;
            for (; i < text.size(); ++i) {
                const int digit = digit_value(text[i]);
                if (digit >= radix)
                    break;
                const A d{static_cast<u64>(digit)};
                if (!overflow) {
                    if (magnitude > static_cast<A>((limit - d) / divisor))
                        overflow = true;
                    else
                        magnitude = magnitude * divisor + d;
                }
            }
            if (i == first_digit)
                return std::unexpected{ParseError::InvalidDigit};
            if (overflow)
                return std::unexpected{ParseError::OutOfRange};
            return ParsedPrefix<T>{from_magnitude<T, A>(magnitude, negative), i};
        }

        template <class F>
        [[nodiscard]] std::expected<ParsedPrefix<F>, ParseError> parse_builtin_float(std::string_view text) {
            if (text.empty())
                return std::unexpected{ParseError::Empty};
            usize skip = 0;
            if (text[0] == '+') {
                skip = 1;
                if (text.size() > 1 && (text[1] == '+' || text[1] == '-'))
                    return std::unexpected{ParseError::InvalidDigit};
            }
            F value{};
            const char *begin = text.data() + skip;
            const char *end = text.data() + text.size();
            const auto result = std::from_chars(begin, end, value);
            if (result.ec == std::errc::result_out_of_range)
                return std::unexpected{ParseError::OutOfRange};
            if (result.ec != std::errc{})
                return std::unexpected{skip == text.size() ? ParseError::InvalidDigit : ParseError::InvalidDigit};
            return ParsedPrefix<F>{value, static_cast<usize>(result.ptr - text.data())};
        }

        [[nodiscard]] bool word_at(std::string_view text, usize at, std::string_view word) noexcept {
            if (text.size() - at < word.size())
                return false;
            for (usize i = 0; i < word.size(); ++i) {
                const char c = text[at + i];
                if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != word[i])
                    return false;
            }
            return true;
        }

        template <class F>
        [[nodiscard]] std::expected<ParsedPrefix<F>, ParseError> parse_wide_float_text(std::string_view text) {
            if (text.empty())
                return std::unexpected{ParseError::Empty};
            usize i = 0;
            bool negative = false;
            if (text[0] == '-' || text[0] == '+') {
                negative = text[0] == '-';
                ++i;
            }
            if (word_at(text, i, "infinity"))
                return ParsedPrefix<F>{negative ? -std::numeric_limits<F>::infinity() : std::numeric_limits<F>::infinity(), i + 8};
            if (word_at(text, i, "inf"))
                return ParsedPrefix<F>{negative ? -std::numeric_limits<F>::infinity() : std::numeric_limits<F>::infinity(), i + 3};
            if (word_at(text, i, "nan"))
                return ParsedPrefix<F>{std::numeric_limits<F>::quiet_NaN(), i + 3};

            const usize number_start = i;
            const bool hex = i + 2 < text.size() && text[i] == '0' && (text[i + 1] == 'x' || text[i + 1] == 'X');
            if (hex)
                i += 2;
            const int radix = hex ? 16 : 10;
            usize digits = 0;
            while (i < text.size() && digit_value(text[i]) < radix) {
                ++i;
                ++digits;
            }
            if (i < text.size() && text[i] == '.') {
                ++i;
                while (i < text.size() && digit_value(text[i]) < radix) {
                    ++i;
                    ++digits;
                }
            }
            if (digits == 0)
                return std::unexpected{ParseError::InvalidDigit};
            const char exponent_mark = hex ? 'p' : 'e';
            if (i < text.size() && (text[i] == exponent_mark || text[i] == exponent_mark - 32)) {
                usize j = i + 1;
                if (j < text.size() && (text[j] == '+' || text[j] == '-'))
                    ++j;
                const usize exponent_digits = j;
                while (j < text.size() && text[j] >= '0' && text[j] <= '9')
                    ++j;
                if (j > exponent_digits)
                    i = j;
            }
            const std::string number{text.substr(number_start, i - number_start)};
            F value = Detail::parse_wide_float<F>(number.c_str());
            if (negative)
                value = -value;
            if (!isfinite(value))
                return std::unexpected{ParseError::OutOfRange};
            return ParsedPrefix<F>{value, i};
        }

    } // namespace

    namespace Detail {

        template <class T>
        std::expected<ParsedPrefix<T>, ParseError> parse_prefix_bytes(std::string_view text, int base) {
            if constexpr (std::same_as<T, f32> || std::same_as<T, f64>) {
                return parse_builtin_float<T>(text);
            } else if constexpr (std::same_as<T, f16>) {
                auto wide = parse_builtin_float<f64>(text);
                if (!wide)
                    return std::unexpected{wide.error()};
                const f16 half{wide->value};
                if (isinf(half) && !std::isinf(wide->value))
                    return std::unexpected{ParseError::OutOfRange};
                return ParsedPrefix<f16>{half, wide->bytes};
            } else if constexpr (std::same_as<T, f128> || std::same_as<T, f256>) {
                return parse_wide_float_text<T>(text);
            } else {
                return parse_integer<T>(text, base);
            }
        }

#define SFT_INSTANTIATE_PARSE(T) template std::expected<ParsedPrefix<T>, ParseError> parse_prefix_bytes<T>(std::string_view, int)
        SFT_INSTANTIATE_PARSE(signed char);
        SFT_INSTANTIATE_PARSE(unsigned char);
        SFT_INSTANTIATE_PARSE(short);
        SFT_INSTANTIATE_PARSE(unsigned short);
        SFT_INSTANTIATE_PARSE(int);
        SFT_INSTANTIATE_PARSE(unsigned int);
        SFT_INSTANTIATE_PARSE(long);
        SFT_INSTANTIATE_PARSE(unsigned long);
        SFT_INSTANTIATE_PARSE(long long);
        SFT_INSTANTIATE_PARSE(unsigned long long);
        SFT_INSTANTIATE_PARSE(u128);
        SFT_INSTANTIATE_PARSE(i128);
        SFT_INSTANTIATE_PARSE(u256);
        SFT_INSTANTIATE_PARSE(i256);
        SFT_INSTANTIATE_PARSE(f16);
        SFT_INSTANTIATE_PARSE(f32);
        SFT_INSTANTIATE_PARSE(f64);
        SFT_INSTANTIATE_PARSE(f128);
        SFT_INSTANTIATE_PARSE(f256);
#undef SFT_INSTANTIATE_PARSE

    } // namespace Detail

    std::expected<bool, ParseError> parse_bool_bytes(std::string_view text) {
        if (text.empty())
            return std::unexpected{ParseError::Empty};
        const auto is = [&](std::string_view word) { return text.size() == word.size() && word_at(text, 0, word); };
        if (is("true") || is("yes") || is("on") || is("1"))
            return true;
        if (is("false") || is("no") || is("off") || is("0"))
            return false;
        return std::unexpected{ParseError::InvalidDigit};
    }

    // ---- streams ----

    std::istream &operator>>(std::istream &in, UString &out) {
        std::istream::sentry sentry{in}; // skips leading white space
        if (!sentry)
            return in;
        std::string word;
        while (true) {
            const int next = in.rdbuf()->sgetc();
            if (next == std::char_traits<char>::eof()) {
                in.setstate(std::ios_base::eofbit);
                break;
            }
            const char c = static_cast<char>(next);
            if (c == ' ' || (c >= '\t' && c <= '\r'))
                break;
            word.push_back(c);
            in.rdbuf()->sbumpc();
        }
        if (word.empty()) {
            in.setstate(std::ios_base::failbit);
        } else if (std::optional<UString> text = UString::try_from_utf8(std::string_view{word})) {
            out = std::move(*text);
        } else {
            in.setstate(std::ios_base::failbit);
        }
        return in;
    }

    std::istream &getline(std::istream &in, UString &out, char delimiter) {
        std::string line;
        if (!std::getline(in, line, delimiter))
            return in;
        if (std::optional<UString> text = UString::try_from_utf8(std::string_view{line}))
            out = std::move(*text);
        else
            in.setstate(std::ios_base::failbit);
        return in;
    }

} // namespace SFT::Foundation

SFT::Foundation::UString operator""_us(const char *text, size_t byte_count) {
    return SFT::Foundation::UString{std::string_view{text, byte_count}};
}

SFT::Foundation::UString operator""_us(const char8_t *text, size_t byte_count) {
    return SFT::Foundation::UString{std::u8string_view{text, byte_count}};
}
