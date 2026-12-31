#pragma once

#include <Foundation/Half.hpp>
#include <Foundation/Types.hpp>
#include <Foundation/UString.hpp>
#include <Foundation/Wide.hpp>
#include <Foundation/WideTraits.hpp>

#include <charconv>
#include <concepts>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <istream>
#include <optional>
#include <ostream>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// The `std::string` toolbox, rebuilt on `UString` (owning) and `ustr` (borrowed view): formatting, number <-> text, parsing, case, trimming,
// splitting, joining, padding, replacing, streams, paths, lossy conversion and hashing. Everything here is inside Foundation and uses nothing else.
//
// Conventions
//  * Arguments: any `UText` -- `UString`, `ustr`, `std::string`, `std::string_view`, `const char *` and string literals. The std forms are
//    checked to be valid UTF-8 on the way in (an invalid one throws `std::invalid_argument`, as `ustr`'s constructor does); a `UString`/`ustr`
//    already is.
//  * Results that are new text are a `UString`. Results that are a part of the argument (trim, without_prefix, ...) are a `ustr` viewing the
//    argument's bytes, so they last as long as it does; passing a temporary `UString`/`std::string` to one of those is a compile error.
//    `ustr` cannot be copied or stored (it is a view you hold for one expression or one scope); keep a `UString` when text has to be kept.
//  * Positions and counts are in Unicode scalars (code points), the way `UString` counts, never bytes.
//  * Text is UTF-8 throughout. Case mapping is the simple one-to-one mapping for Latin (including Latin-1 and Extended-A/Additional), Greek,
//    Cyrillic, Armenian, fullwidth Latin, roman numerals and circled letters; it does not do special casing (`ß` stays `ß`, not `SS`) or
//    locale rules (Turkish dotted/dotless i). Whitespace is Unicode's White_Space property.

namespace SFT::Foundation {

    /// Text that can be read as UTF-8: `UString`, `ustr`, and anything that converts to `std::string_view`.
    template <class T>
    concept UText = std::same_as<std::remove_cvref_t<T>, UString> || std::same_as<std::remove_cvref_t<T>, ustr> ||
                    std::convertible_to<const std::remove_cvref_t<T> &, std::string_view>;

    /// Text whose bytes a result may refer to: an lvalue, or a view type. A temporary owner would leave the result dangling.
    template <class T>
    concept BorrowedText = UText<T> && !(std::is_rvalue_reference_v<T> && (std::same_as<std::remove_cvref_t<T>, UString> ||
                                                                           std::same_as<std::remove_cvref_t<T>, std::string> ||
                                                                           std::same_as<std::remove_cvref_t<T>, ustr>));

    namespace Detail {

        /// Throws `std::invalid_argument` unless `text` is valid UTF-8.
        void require_utf8(std::string_view text);

        /// The UTF-8 bytes of `text`, checked when they came from a std type.
        template <class T>
        [[nodiscard]] std::string_view text_view(const T &text) {
            if constexpr (std::same_as<T, UString> || std::same_as<T, ustr>) {
                return text.cpp_string_view();
            } else {
                const std::string_view bytes{text};
                require_utf8(bytes);
                return bytes;
            }
        }

        /// Text a std function produced (e.g. `std::format`), as a `UString`; anything not valid UTF-8 becomes U+FFFD.
        [[nodiscard]] UString finish_text(std::string &&produced);

        /// Appends `produced` to `out` the same way.
        void append_text(UString &out, std::string &&produced);

        /// A `ustr` over bytes that are a sub-range of valid text, cut at scalar boundaries.
        [[nodiscard]] inline ustr view_of(std::string_view bytes) {
            return ustr{bytes};
        }

        [[nodiscard]] UString lower_impl(std::string_view text);
        [[nodiscard]] UString upper_impl(std::string_view text);
        [[nodiscard]] UString ascii_lower_impl(std::string_view text);
        [[nodiscard]] UString ascii_upper_impl(std::string_view text);
        [[nodiscard]] int compare_icase_impl(std::string_view a, std::string_view b);
        [[nodiscard]] std::string_view trim_impl(std::string_view text, int mode);
        [[nodiscard]] std::string_view trim_chars_impl(std::string_view text, std::string_view chars, int mode);
        [[nodiscard]] std::vector<UString> split_impl(std::string_view text, std::string_view delimiter, usize max_pieces, bool skip_empty);
        [[nodiscard]] std::vector<UString> split_whitespace_impl(std::string_view text);
        [[nodiscard]] std::vector<UString> lines_impl(std::string_view text);
        [[nodiscard]] UString pad_impl(std::string_view text, usize width, char32_t fill, int mode);
        [[nodiscard]] UString truncate_impl(std::string_view text, usize max_scalars, std::string_view ellipsis);
        [[nodiscard]] UString replace_impl(std::string_view text, std::string_view from, std::string_view to, usize max_count);
        [[nodiscard]] UString reverse_impl(std::string_view text);
        [[nodiscard]] usize count_impl(std::string_view text, std::string_view needle);
        [[nodiscard]] usize scalar_count_impl(std::string_view text);

    } // namespace Detail

    // ---- code points ----

    [[nodiscard]] constexpr bool is_ascii_digit(char32_t c) noexcept {
        return c >= U'0' && c <= U'9';
    }
    [[nodiscard]] constexpr bool is_ascii_upper(char32_t c) noexcept {
        return c >= U'A' && c <= U'Z';
    }
    [[nodiscard]] constexpr bool is_ascii_lower(char32_t c) noexcept {
        return c >= U'a' && c <= U'z';
    }
    [[nodiscard]] constexpr bool is_ascii_alpha(char32_t c) noexcept {
        return is_ascii_upper(c) || is_ascii_lower(c);
    }
    [[nodiscard]] constexpr bool is_ascii_alnum(char32_t c) noexcept {
        return is_ascii_alpha(c) || is_ascii_digit(c);
    }
    [[nodiscard]] constexpr bool is_ascii_hex_digit(char32_t c) noexcept {
        return is_ascii_digit(c) || (c >= U'a' && c <= U'f') || (c >= U'A' && c <= U'F');
    }
    [[nodiscard]] constexpr bool is_ascii_punct(char32_t c) noexcept {
        return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E);
    }
    /// Unicode White_Space: tab..CR, space, NEL, NBSP, the Unicode spaces, line/paragraph separators, ideographic space.
    [[nodiscard]] bool is_whitespace(char32_t c) noexcept;
    /// One-to-one lowercase / uppercase of a scalar (see the notes at the top); anything unmapped is returned as is.
    [[nodiscard]] char32_t to_lower(char32_t c) noexcept;
    [[nodiscard]] char32_t to_upper(char32_t c) noexcept;

    // ---- formatting ----

    /// `std::format` producing a `UString`. The format string is checked at compile time. Text arguments (`UString`, `ustr`, `std::string`, ...)
    /// format as their characters, and every Foundation numeric type (`f16`, `u128`, `f256`, ...) formats with the usual specifiers.
    template <class... Args>
    [[nodiscard]] UString uformat(std::format_string<Args...> format, Args &&...args) {
        return Detail::finish_text(std::format(format, std::forward<Args>(args)...));
    }

    /// Appends the formatted text to `out`, and returns `out`.
    template <class... Args>
    UString &uformat_to(UString &out, std::format_string<Args...> format, Args &&...args) {
        Detail::append_text(out, std::format(format, std::forward<Args>(args)...));
        return out;
    }

    /// The number of bytes `uformat(format, args...)` would take.
    template <class... Args>
    [[nodiscard]] usize uformat_size(std::format_string<Args...> format, Args &&...args) {
        return static_cast<usize>(std::formatted_size(format, std::forward<Args>(args)...));
    }

    /// A format string known only at run time (loaded from a file, translated, ...). Throws `std::format_error` if it is malformed or does
    /// not match the arguments, and `std::invalid_argument` if it is not valid UTF-8.
    template <UText F, class... Args>
    [[nodiscard]] UString uformat_runtime(const F &format, Args &&...args) {
        return Detail::finish_text(std::vformat(Detail::text_view(format), std::make_format_args(args...)));
    }

    /// `std::vformat` producing a `UString`, for callers that already hold a `std::format_args`.
    [[nodiscard]] UString uvformat(std::string_view format, std::format_args args);

    // ---- numbers to text (`std::to_string`, with every Foundation type, bases and float formats) ----

    /// "true" / "false".
    template <class T>
        requires std::same_as<T, bool>
    [[nodiscard]] UString to_ustring(T value) {
        return UString{value ? "true" : "false"};
    }

    /// A built-in integer in `base` (2..36; letters lowercase). Throws `std::invalid_argument` for another base. `char` and the wide character
    /// types are not numbers here: `to_ustring(char32_t)` is the one-scalar text.
    template <std::integral T>
        requires(!std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t> && !std::same_as<T, char8_t> &&
                 !std::same_as<T, char16_t> && !std::same_as<T, char32_t> && sizeof(T) <= 8)
    [[nodiscard]] UString to_ustring(T value, int base = 10) {
        if (base < 2 || base > 36)
            throw std::invalid_argument{"to_ustring: the base must be 2..36"};
        char buffer[72];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, value, base);
        return UString{std::string_view{buffer, static_cast<usize>(result.ptr - buffer)}};
    }

    /// The 128- and 256-bit integers, in `base` 2..36.
    [[nodiscard]] UString to_ustring(u128 value, int base = 10);
    [[nodiscard]] UString to_ustring(i128 value, int base = 10);
    [[nodiscard]] UString to_ustring(const u256 &value, int base = 10);
    [[nodiscard]] UString to_ustring(const i256 &value, int base = 10);

    /// The shortest text that reads back as the same value.
    [[nodiscard]] UString to_ustring(f32 value);
    [[nodiscard]] UString to_ustring(f64 value);
    [[nodiscard]] UString to_ustring(f16 value);
    [[nodiscard]] UString to_ustring(f128 value);
    [[nodiscard]] UString to_ustring(const f256 &value);
    /// `std::to_chars` formatting (`fixed`, `scientific`, `general`, `hex`) with `precision` digits (negative = shortest).
    [[nodiscard]] UString to_ustring(f64 value, std::chars_format format, int precision = -1);

    /// One code point as text. Throws `std::invalid_argument` for a surrogate or a value above U+10FFFF.
    [[nodiscard]] UString to_ustring(char32_t scalar);

    /// A copy of any text (checked if it is a std type).
    template <class T>
        requires(UText<T> && !std::same_as<std::remove_cvref_t<T>, std::filesystem::path>)
    [[nodiscard]] UString to_ustring(const T &text) {
        return UString{Detail::text_view(text)};
    }

    /// A path's text (lossy where the path is not valid UTF-8, which only happens on Linux/macOS file names that are not).
    template <class T>
        requires std::same_as<std::remove_cvref_t<T>, std::filesystem::path>
    [[nodiscard]] UString to_ustring(const T &path);

    /// The path named by `text`.
    template <UText T>
    [[nodiscard]] std::filesystem::path to_path(const T &text) {
        const std::string_view bytes = Detail::text_view(text);
        return std::filesystem::path{std::u8string{reinterpret_cast<const char8_t *>(bytes.data()), bytes.size()}};
    }

    /// `human_readable_time` (Utils.hpp) as a `UString`.
    [[nodiscard]] UString human_readable_time_ustring(f64 seconds);

    // ---- bytes to text ----

    /// Valid UTF-8 from arbitrary bytes: each invalid byte becomes U+FFFD, valid sequences are kept.
    [[nodiscard]] UString from_utf8_lossy(std::string_view bytes);
    [[nodiscard]] UString from_utf8_lossy(std::u8string_view bytes);

    /// The whole file as text; `nullopt` if it cannot be read or is not valid UTF-8 (a UTF-8 byte order mark is dropped).
    [[nodiscard]] std::optional<UString> read_file_to_ustring(const std::filesystem::path &path);
    /// The whole file, invalid bytes replaced by U+FFFD; `nullopt` only if it cannot be read.
    [[nodiscard]] std::optional<UString> read_file_to_ustring_lossy(const std::filesystem::path &path);

    template <class T>
        requires std::same_as<std::remove_cvref_t<T>, std::filesystem::path>
    [[nodiscard]] UString to_ustring(const T &path) {
        const std::u8string text = path.u8string();
        return from_utf8_lossy(std::u8string_view{text});
    }

    // ---- text to numbers (`std::stoi` and friends, without exceptions) ----

    enum class ParseError : u8 {
        /// Nothing to read.
        Empty,
        /// No digits, or a character that is not a digit of the base (also a minus sign on an unsigned type).
        InvalidDigit,
        /// The value does not fit the type.
        OutOfRange,
        /// A number was read but text follows it (whole-text parse only).
        TrailingText,
        /// The base is not 0 or 2..36.
        InvalidBase,
    };

    [[nodiscard]] constexpr std::string_view to_string(ParseError error) noexcept {
        switch (error) {
        case ParseError::Empty:
            return "empty text";
        case ParseError::InvalidDigit:
            return "invalid digit";
        case ParseError::OutOfRange:
            return "value out of range";
        case ParseError::TrailingText:
            return "unexpected text after the number";
        case ParseError::InvalidBase:
            return "invalid base";
        }
        return "unknown parse error";
    }

    /// A number read from the front of some text, and how many bytes it took.
    template <class T>
    struct ParsedPrefix {
        T value;
        usize bytes;
    };

    /// Numbers `parse_number` reads: every built-in integer (not `bool`/characters), `u128`, `i128`, `u256`, `i256`, `f16`, `f32`, `f64`, `f128`, `f256`.
    template <class T>
    concept ParseNumber =
        (std::integral<T> && !std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t> && !std::same_as<T, char8_t> &&
         !std::same_as<T, char16_t> && !std::same_as<T, char32_t> && sizeof(T) <= 8) ||
        std::same_as<T, u128> || std::same_as<T, i128> || std::same_as<T, u256> || std::same_as<T, i256> || std::same_as<T, f16> ||
        std::same_as<T, f32> || std::same_as<T, f64> || std::same_as<T, f128> || std::same_as<T, f256>;

    namespace Detail {
        template <class T>
        [[nodiscard]] std::expected<ParsedPrefix<T>, ParseError> parse_prefix_bytes(std::string_view text, int base);
    }

    /// Reads a number from the front of `text`: an optional sign, then digits (integers: in `base` 2..36, or 0 to take 0x / 0b / 0o prefixes
    /// and decimal otherwise; floats: decimal with optional fraction and exponent, `inf`, `nan`; `f128`/`f256` also hex floats). No leading
    /// white space is skipped. Like `std::stoi` with its position, minus the exceptions.
    template <ParseNumber T, UText S>
    [[nodiscard]] std::expected<ParsedPrefix<T>, ParseError> parse_number_prefix(const S &text, int base = 10) {
        return Detail::parse_prefix_bytes<T>(Detail::text_view(text), base);
    }

    /// Reads all of `text` as one number (`TrailingText` if anything follows it).
    template <ParseNumber T, UText S>
    [[nodiscard]] std::expected<T, ParseError> parse_number(const S &text, int base = 10) {
        const std::string_view bytes = Detail::text_view(text);
        auto prefix = Detail::parse_prefix_bytes<T>(bytes, base);
        if (!prefix)
            return std::unexpected{prefix.error()};
        if (prefix->bytes != bytes.size())
            return std::unexpected{ParseError::TrailingText};
        return prefix->value;
    }

    /// true/false, yes/no, on/off, 1/0, in any case.
    [[nodiscard]] std::expected<bool, ParseError> parse_bool_bytes(std::string_view text);
    template <UText S>
    [[nodiscard]] std::expected<bool, ParseError> parse_bool(const S &text) {
        return parse_bool_bytes(Detail::text_view(text));
    }

    // ---- case ----

    template <UText S>
    [[nodiscard]] UString to_lower(const S &text) {
        return Detail::lower_impl(Detail::text_view(text));
    }
    template <UText S>
    [[nodiscard]] UString to_upper(const S &text) {
        return Detail::upper_impl(Detail::text_view(text));
    }
    /// Only A-Z / a-z change.
    template <UText S>
    [[nodiscard]] UString ascii_to_lower(const S &text) {
        return Detail::ascii_lower_impl(Detail::text_view(text));
    }
    template <UText S>
    [[nodiscard]] UString ascii_to_upper(const S &text) {
        return Detail::ascii_upper_impl(Detail::text_view(text));
    }
    /// Equal ignoring case (the simple mapping above).
    template <UText A, UText B>
    [[nodiscard]] bool equals_ignore_case(const A &a, const B &b) {
        return Detail::compare_icase_impl(Detail::text_view(a), Detail::text_view(b)) == 0;
    }
    /// -1, 0, +1 comparing scalar by scalar after lowercasing.
    template <UText A, UText B>
    [[nodiscard]] int compare_ignore_case(const A &a, const B &b) {
        return Detail::compare_icase_impl(Detail::text_view(a), Detail::text_view(b));
    }
    template <UText A, UText B>
    [[nodiscard]] bool equals_ignore_ascii_case(const A &a, const B &b) {
        const std::string_view x = Detail::text_view(a);
        const std::string_view y = Detail::text_view(b);
        if (x.size() != y.size())
            return false;
        for (usize i = 0; i < x.size(); ++i) {
            const auto lower = [](unsigned char c) { return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c; };
            if (lower(static_cast<unsigned char>(x[i])) != lower(static_cast<unsigned char>(y[i])))
                return false;
        }
        return true;
    }

    // ---- trimming, prefixes and suffixes (results view the argument) ----

    /// Without leading and trailing white space.
    template <class T>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr trim(T &&text) {
        return Detail::view_of(Detail::trim_impl(Detail::text_view(text), 0));
    }
    template <class T>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr trim_start(T &&text) {
        return Detail::view_of(Detail::trim_impl(Detail::text_view(text), 1));
    }
    template <class T>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr trim_end(T &&text) {
        return Detail::view_of(Detail::trim_impl(Detail::text_view(text), 2));
    }
    /// Without leading and trailing scalars that are any of `chars` (`trim_chars("--a--", "-")` is "a").
    template <class T, UText C>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr trim_chars(T &&text, const C &chars) {
        return Detail::view_of(Detail::trim_chars_impl(Detail::text_view(text), Detail::text_view(chars), 0));
    }
    template <class T, UText C>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr trim_chars_start(T &&text, const C &chars) {
        return Detail::view_of(Detail::trim_chars_impl(Detail::text_view(text), Detail::text_view(chars), 1));
    }
    template <class T, UText C>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr trim_chars_end(T &&text, const C &chars) {
        return Detail::view_of(Detail::trim_chars_impl(Detail::text_view(text), Detail::text_view(chars), 2));
    }
    /// `text` without `prefix` / `suffix` if it has it, else `text` itself.
    template <class T, UText P>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr without_prefix(T &&text, const P &prefix) {
        std::string_view bytes = Detail::text_view(text);
        const std::string_view cut = Detail::text_view(prefix);
        if (bytes.starts_with(cut))
            bytes.remove_prefix(cut.size());
        return Detail::view_of(bytes);
    }
    template <class T, UText P>
        requires BorrowedText<T &&>
    [[nodiscard]] ustr without_suffix(T &&text, const P &suffix) {
        std::string_view bytes = Detail::text_view(text);
        const std::string_view cut = Detail::text_view(suffix);
        if (bytes.ends_with(cut))
            bytes.remove_suffix(cut.size());
        return Detail::view_of(bytes);
    }
    /// Nothing but white space (or nothing).
    template <UText S>
    [[nodiscard]] bool is_blank(const S &text) {
        return Detail::trim_impl(Detail::text_view(text), 0).empty();
    }

    // ---- splitting and joining ----

    /// The pieces between occurrences of `delimiter`, as owned text. `max_pieces` of 0 means no limit; when the limit is reached the rest of
    /// the text is the last piece. `skip_empty` drops empty pieces. An empty `delimiter` splits into single scalars.
    template <UText S, UText D>
    [[nodiscard]] std::vector<UString> split(const S &text, const D &delimiter, usize max_pieces = 0, bool skip_empty = false) {
        return Detail::split_impl(Detail::text_view(text), Detail::text_view(delimiter), max_pieces, skip_empty);
    }
    /// Pieces separated by runs of white space, none empty.
    template <UText S>
    [[nodiscard]] std::vector<UString> split_whitespace(const S &text) {
        return Detail::split_whitespace_impl(Detail::text_view(text));
    }
    /// Lines, ended by \n, \r\n or a lone \r. The terminators are not part of the lines, and a final terminator does not make an empty last line.
    template <UText S>
    [[nodiscard]] std::vector<UString> split_lines(const S &text) {
        return Detail::lines_impl(Detail::text_view(text));
    }
    /// The pieces without copying: `callback(const ustr &)` is called for each, in order, and the views are valid during the call only.
    /// Return `false` from the callback to stop.
    template <class T, UText D, class Callback>
        requires BorrowedText<T &&>
    void split_each(T &&text, const D &delimiter, Callback &&callback) {
        const std::string_view bytes = Detail::text_view(text);
        const std::string_view cut = Detail::text_view(delimiter);
        usize start = 0;
        const auto emit = [&](std::string_view piece) {
            const ustr view{piece};
            if constexpr (std::same_as<std::invoke_result_t<Callback &, const ustr &>, bool>) {
                return callback(view);
            } else {
                callback(view);
                return true;
            }
        };
        if (cut.empty()) {
            emit(bytes);
            return;
        }
        while (true) {
            const usize at = bytes.find(cut, start);
            if (at == std::string_view::npos) {
                emit(bytes.substr(start));
                return;
            }
            if (!emit(bytes.substr(start, at - start)))
                return;
            start = at + cut.size();
        }
    }
    /// Cuts at the first `delimiter`: the text before and after it, or `nullopt` if it does not occur.
    template <UText S, UText D>
    [[nodiscard]] std::optional<std::pair<UString, UString>> split_once(const S &text, const D &delimiter) {
        const std::string_view bytes = Detail::text_view(text);
        const std::string_view cut = Detail::text_view(delimiter);
        const usize at = bytes.find(cut);
        if (cut.empty() || at == std::string_view::npos)
            return std::nullopt;
        return std::pair<UString, UString>{UString{bytes.substr(0, at)}, UString{bytes.substr(at + cut.size())}};
    }
    /// All the pieces (any `UText`), with `separator` between them.
    template <std::ranges::input_range R, UText Sep>
        requires UText<std::ranges::range_value_t<R>>
    [[nodiscard]] UString join(R &&pieces, const Sep &separator) {
        const std::string_view glue = Detail::text_view(separator);
        std::string joined;
        bool first = true;
        for (auto &&piece : pieces) {
            if (!first)
                joined.append(glue);
            first = false;
            joined.append(Detail::text_view(piece));
        }
        return UString{std::string_view{joined}};
    }

    // ---- building and reshaping ----

    /// `text` repeated `times` times.
    template <UText S>
    [[nodiscard]] UString repeat_text(const S &text, usize times) {
        const std::string_view bytes = Detail::text_view(text);
        std::string out;
        out.reserve(bytes.size() * times);
        for (usize i = 0; i < times; ++i)
            out.append(bytes);
        return UString{std::string_view{out}};
    }
    /// Padded with `fill` on the left / right / both sides to `width` scalars (text already that long is unchanged; centering puts the extra
    /// scalar on the right).
    template <UText S>
    [[nodiscard]] UString pad_start(const S &text, usize width, char32_t fill = U' ') {
        return Detail::pad_impl(Detail::text_view(text), width, fill, 0);
    }
    template <UText S>
    [[nodiscard]] UString pad_end(const S &text, usize width, char32_t fill = U' ') {
        return Detail::pad_impl(Detail::text_view(text), width, fill, 1);
    }
    template <UText S>
    [[nodiscard]] UString pad_center(const S &text, usize width, char32_t fill = U' ') {
        return Detail::pad_impl(Detail::text_view(text), width, fill, 2);
    }
    /// At most `max_scalars` scalars, the last ones replaced by `ellipsis` when the text was cut.
    template <UText S, UText E = const char *>
    [[nodiscard]] UString truncate(const S &text, usize max_scalars, const E &ellipsis = "\xE2\x80\xA6") {
        return Detail::truncate_impl(Detail::text_view(text), max_scalars, Detail::text_view(ellipsis));
    }
    /// Every occurrence of `from` replaced by `to` (`max_count` 0 = all). Throws `std::invalid_argument` for an empty `from`.
    template <UText S, UText A, UText B>
    [[nodiscard]] UString replaced(const S &text, const A &from, const B &to, usize max_count = 0) {
        return Detail::replace_impl(Detail::text_view(text), Detail::text_view(from), Detail::text_view(to), max_count);
    }
    /// The scalars in reverse order.
    template <UText S>
    [[nodiscard]] UString reversed(const S &text) {
        return Detail::reverse_impl(Detail::text_view(text));
    }
    /// Non-overlapping occurrences of `needle`.
    template <UText S, UText N>
    [[nodiscard]] usize count_matches(const S &text, const N &needle) {
        return Detail::count_impl(Detail::text_view(text), Detail::text_view(needle));
    }
    /// Number of scalars (what `UString::size()` returns), for any text.
    template <UText S>
    [[nodiscard]] usize scalar_count(const S &text) {
        return Detail::scalar_count_impl(Detail::text_view(text));
    }

    // ---- streams ----

    /// Reads one white-space-delimited word, like `std::cin >> std::string`. Sets `failbit` if no word came, or if the word is not valid UTF-8.
    std::istream &operator>>(std::istream &in, UString &out);
    /// Reads a line up to `delimiter` (not stored), like `std::getline`. Sets `failbit` if the line is not valid UTF-8.
    std::istream &getline(std::istream &in, UString &out, char delimiter = '\n');

    /// `std::ostringstream` for `UString`: `builder << "x = " << 5 << ' ' << some_f16 << some_ustr;` Anything `std::format` can print works, with
    /// the default format; `append` takes a format string.
    class UStringBuilder {
      public:
        UStringBuilder() = default;

        template <class T>
        UStringBuilder &operator<<(const T &value) {
            if constexpr (UText<T>) {
                text_.append(Detail::text_view(value));
            } else if constexpr (std::same_as<T, char32_t>) {
                text_.append(to_ustring(value).cpp_string_view());
            } else {
                text_.append(std::format("{}", value));
            }
            return *this;
        }

        /// Appends `std::format(format, args...)`.
        template <class... Args>
        UStringBuilder &append(std::format_string<Args...> format, Args &&...args) {
            text_.append(std::format(format, std::forward<Args>(args)...));
            return *this;
        }

        /// The text so far (invalid bytes, which only std strings of bad data can add, become U+FFFD).
        [[nodiscard]] UString str() const {
            return Detail::finish_text(std::string{text_});
        }
        /// The text so far, and empties the builder.
        [[nodiscard]] UString take() {
            UString result = Detail::finish_text(std::move(text_));
            text_.clear();
            return result;
        }
        [[nodiscard]] usize byte_size() const noexcept {
            return text_.size();
        }
        [[nodiscard]] bool empty() const noexcept {
            return text_.empty();
        }
        void clear() noexcept {
            text_.clear();
        }
        void reserve(usize bytes) {
            text_.reserve(bytes);
        }

      private:
        std::string text_;
    };

    // ---- keys ----

    /// Transparent hash and equality over the bytes, so `std::unordered_map<UString, V, UTextHash, UTextEqual>::find` takes a `ustr`,
    /// `std::string_view` or literal without building a `UString`. Equal text hashes equal whichever type holds it.
    struct UTextHash {
        using is_transparent = void;
        template <UText S>
        [[nodiscard]] usize operator()(const S &text) const {
            return std::hash<std::string_view>{}(Detail::text_view(text));
        }
    };
    struct UTextEqual {
        using is_transparent = void;
        template <UText A, UText B>
        [[nodiscard]] bool operator()(const A &a, const B &b) const {
            return Detail::text_view(a) == Detail::text_view(b);
        }
    };
    /// Orders by scalar value (UTF-8 byte order is scalar order), for `std::map`/`std::set` with the same lookups.
    struct UTextLess {
        using is_transparent = void;
        template <UText A, UText B>
        [[nodiscard]] bool operator()(const A &a, const B &b) const {
            return Detail::text_view(a) < Detail::text_view(b);
        }
    };
    /// The same, ignoring case (`equals_ignore_case`).
    struct UTextIHash {
        using is_transparent = void;
        template <UText S>
        [[nodiscard]] usize operator()(const S &text) const {
            return std::hash<std::string_view>{}(Detail::lower_impl(Detail::text_view(text)).cpp_string_view());
        }
    };
    struct UTextIEqual {
        using is_transparent = void;
        template <UText A, UText B>
        [[nodiscard]] bool operator()(const A &a, const B &b) const {
            return equals_ignore_case(a, b);
        }
    };

} // namespace SFT::Foundation

template <>
struct std::formatter<SFT::Foundation::ParseError> : std::formatter<std::string_view> {
    auto format(SFT::Foundation::ParseError value, auto &ctx) const {
        return std::formatter<std::string_view>::format(SFT::Foundation::to_string(value), ctx);
    }
};

/// `"text"_us`: an owned `UString` (`_ustr` is the borrowed `ustr`).
[[nodiscard]] SFT::Foundation::UString operator""_us(const char *text, size_t byte_count);
[[nodiscard]] SFT::Foundation::UString operator""_us(const char8_t *text, size_t byte_count);

namespace SFT::Foundation::Literals {
    using ::operator""_us;
}
