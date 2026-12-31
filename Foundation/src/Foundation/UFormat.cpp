#include <Foundation/UFormat.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <iomanip>

namespace SFT::Foundation {

    namespace {

        // ---- small UTF-8 helpers (text here is always valid) ----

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

        [[nodiscard]] char32_t decode_scalar(std::string_view text, usize at, usize &length) noexcept {
            const auto byte = [&](usize i) { return static_cast<unsigned char>(text[at + i]); };
            const unsigned char lead = byte(0);
            length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
            switch (length) {
            case 1:
                return lead;
            case 2:
                return static_cast<char32_t>(((lead & 0x1Fu) << 6) | (byte(1) & 0x3Fu));
            case 3:
                return static_cast<char32_t>(((lead & 0x0Fu) << 12) | ((byte(1) & 0x3Fu) << 6) | (byte(2) & 0x3Fu));
            default:
                return static_cast<char32_t>(((lead & 0x07u) << 18) | ((byte(1) & 0x3Fu) << 12) | ((byte(2) & 0x3Fu) << 6) | (byte(3) & 0x3Fu));
            }
        }

        [[nodiscard]] std::u32string to_scalars(std::string_view text) {
            std::u32string out;
            for (usize at = 0; at < text.size();) {
                usize length = 0;
                out.push_back(decode_scalar(text, at, length));
                at += length;
            }
            return out;
        }

        [[nodiscard]] std::string from_scalars(std::u32string_view scalars) {
            std::string out;
            for (const char32_t c : scalars)
                put_scalar(out, c);
            return out;
        }

        [[nodiscard]] UString make(std::string_view bytes) {
            return UString{bytes};
        }

        [[nodiscard]] bool valid_scalar(char32_t c) noexcept {
            return c != 0 && c <= 0x10FFFF && !(c >= 0xD800 && c <= 0xDFFF);
        }

    } // namespace

    // =======================================================================================================================================
    // NumberFormat

    namespace {
        [[nodiscard]] NumberFormat make_format(const char *group, const char *decimal, u8 primary = 3, u8 secondary = 3) {
            NumberFormat format;
            format.group_separator = group;
            format.decimal_separator = decimal;
            format.primary_group = primary;
            format.secondary_group = secondary;
            return format;
        }
    } // namespace

    const NumberFormat &NumberFormat::en_us() {
        static const NumberFormat format = make_format(",", ".");
        return format;
    }
    const NumberFormat &NumberFormat::en_in() {
        static const NumberFormat format = make_format(",", ".", 3, 2);
        return format;
    }
    const NumberFormat &NumberFormat::de_de() {
        static const NumberFormat format = make_format(".", ",");
        return format;
    }
    const NumberFormat &NumberFormat::de_ch() {
        static const NumberFormat format = make_format("\xE2\x80\x99", ".");
        return format;
    }
    const NumberFormat &NumberFormat::fr_fr() {
        static const NumberFormat format = make_format("\xE2\x80\xAF", ",");
        return format;
    }
    const NumberFormat &NumberFormat::es_es() {
        static const NumberFormat format = [] {
            NumberFormat f = make_format(".", ",");
            f.min_grouping_digits = 2;
            return f;
        }();
        return format;
    }
    const NumberFormat &NumberFormat::ru_ru() {
        static const NumberFormat format = make_format("\xC2\xA0", ",");
        return format;
    }
    const NumberFormat &NumberFormat::ar_eg() {
        static const NumberFormat format = [] {
            NumberFormat f = make_format("\xD9\xAC", "\xD9\xAB");
            f.zero_digit = 0x0660;
            return f;
        }();
        return format;
    }
    const NumberFormat &NumberFormat::si() {
        static const NumberFormat format = [] {
            NumberFormat f = make_format("\xE2\x80\x89", ".");
            f.min_grouping_digits = 2; // SI leaves four-digit numbers ungrouped
            return f;
        }();
        return format;
    }
    const NumberFormat &NumberFormat::plain() {
        static const NumberFormat format = make_format("", ".");
        return format;
    }
    const NumberFormat &NumberFormat::for_locale(std::string_view tag) {
        std::string key;
        for (const char c : tag)
            key.push_back(c == '_' ? '-' : static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
        if (key == "en-in" || key == "hi-in" || key == "hi")
            return en_in();
        if (key == "de-ch" || key == "it-ch" || key == "fr-ch")
            return de_ch();
        if (key.starts_with("de") || key.starts_with("nl") || key.starts_with("it") || key.starts_with("pt") || key.starts_with("tr") ||
            key.starts_with("id") || key.starts_with("da") || key.starts_with("el"))
            return de_de();
        if (key.starts_with("fr") || key.starts_with("nb") || key.starts_with("no") || key.starts_with("sv") || key.starts_with("fi") ||
            key.starts_with("cs") || key.starts_with("sk") || key.starts_with("uk"))
            return key.starts_with("fr") ? fr_fr() : ru_ru();
        if (key.starts_with("es") || key.starts_with("pl"))
            return es_es();
        if (key.starts_with("ru") || key.starts_with("bg"))
            return ru_ru();
        if (key.starts_with("ar"))
            return ar_eg();
        return en_us();
    }

    NumberFormat NumberFormat::with_fraction(i32 minimum, i32 maximum) const {
        NumberFormat copy = *this;
        copy.min_fraction_digits = minimum;
        copy.max_fraction_digits = maximum;
        return copy;
    }
    NumberFormat NumberFormat::with_separators(UString group, UString decimal) const {
        NumberFormat copy = *this;
        copy.group_separator = std::move(group);
        copy.decimal_separator = std::move(decimal);
        return copy;
    }
    NumberFormat NumberFormat::with_rounding(RoundingMode mode) const {
        NumberFormat copy = *this;
        copy.rounding = mode;
        return copy;
    }
    NumberFormat NumberFormat::with_plus(bool show) const {
        NumberFormat copy = *this;
        copy.show_plus = show;
        return copy;
    }

    // =======================================================================================================================================
    // Decimal

    namespace Detail {

        namespace {
            [[nodiscard]] bool word_is(std::string_view text, usize at, std::string_view word) noexcept {
                if (text.size() - at < word.size())
                    return false;
                for (usize i = 0; i < word.size(); ++i) {
                    const char c = text[at + i];
                    if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != word[i])
                        return false;
                }
                return true;
            }

            void strip_leading_zeros(std::string &digits) {
                const usize first = digits.find_first_not_of('0');
                if (first == std::string::npos)
                    digits = "0";
                else if (first > 0)
                    digits.erase(0, first);
            }

            [[nodiscard]] bool all_zero(std::string_view digits) noexcept {
                return digits.find_first_not_of('0') == std::string_view::npos;
            }

            /// Adds one to a decimal digit string.
            void increment_digits(std::string &digits) {
                for (usize i = digits.size(); i-- > 0;) {
                    if (digits[i] == '9') {
                        digits[i] = '0';
                    } else {
                        ++digits[i];
                        return;
                    }
                }
                digits.insert(digits.begin(), '1');
            }
        } // namespace

        Decimal decimal_from_text(std::string_view text) {
            Decimal value;
            usize i = 0;
            if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
                value.negative = text[i] == '-';
                ++i;
            }
            if (word_is(text, i, "inf")) {
                value.kind = Decimal::Kind::Infinity;
                return value;
            }
            if (word_is(text, i, "nan")) {
                value.kind = Decimal::Kind::NotANumber;
                value.negative = false;
                return value;
            }
            std::string digits;
            i32 fraction = 0;
            bool point = false;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (c >= '0' && c <= '9') {
                    digits.push_back(c);
                    if (point)
                        ++fraction;
                } else if (c == '.' && !point) {
                    point = true;
                } else {
                    break;
                }
            }
            i32 exponent = 0;
            if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
                ++i;
                bool negative_exponent = false;
                if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
                    negative_exponent = text[i] == '-';
                    ++i;
                }
                for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i)
                    exponent = std::min(exponent * 10 + (text[i] - '0'), 100000);
                if (negative_exponent)
                    exponent = -exponent;
            }
            if (digits.empty())
                digits = "0";
            strip_leading_zeros(digits);
            value.digits = std::move(digits);
            value.scale = fraction - exponent;
            if (all_zero(value.digits)) {
                value.digits = "0";
                value.scale = 0;
                value.negative = false;
            }
            return value;
        }

        Decimal decimal_rounded(Decimal value, i32 target, RoundingMode mode) {
            if (value.kind != Decimal::Kind::Finite || value.scale <= target)
                return value;
            const usize drop = static_cast<usize>(value.scale - target);
            const std::string &digits = value.digits;
            std::string kept = digits.size() > drop ? digits.substr(0, digits.size() - drop) : std::string{};
            const std::string dropped = digits.size() > drop ? digits.substr(digits.size() - drop) : std::string(drop - digits.size(), '0') + digits;
            const char first = dropped[0];
            const bool rest_nonzero = !all_zero(std::string_view{dropped}.substr(1));
            const bool any = first != '0' || rest_nonzero;
            const bool above = first > '5' || (first == '5' && rest_nonzero);
            const bool tie = first == '5' && !rest_nonzero;
            const bool odd = !kept.empty() && ((kept.back() - '0') & 1) != 0;
            bool away = false;
            switch (mode) {
            case RoundingMode::Up:
                away = any;
                break;
            case RoundingMode::Down:
                break;
            case RoundingMode::Floor:
                away = any && value.negative;
                break;
            case RoundingMode::Ceiling:
                away = any && !value.negative;
                break;
            case RoundingMode::HalfUp:
                away = first >= '5';
                break;
            case RoundingMode::HalfDown:
                away = above;
                break;
            case RoundingMode::HalfEven:
                away = above || (tie && odd);
                break;
            }
            if (kept.empty())
                kept = "0";
            if (away)
                increment_digits(kept);
            strip_leading_zeros(kept);
            value.digits = std::move(kept);
            value.scale = target;
            if (all_zero(value.digits))
                value.negative = false;
            return value;
        }

        namespace {
            void append_digit(std::string &out, char digit, char32_t zero) {
                put_scalar(out, zero + static_cast<char32_t>(digit - '0'));
            }
        } // namespace

        UString render_decimal(Decimal value, const NumberFormat &format) {
            std::string body;
            if (value.kind == Decimal::Kind::NotANumber) {
                body = "NaN";
                value.negative = false;
            } else if (value.kind == Decimal::Kind::Infinity) {
                body = "\xE2\x88\x9E";
            } else {
                if (format.max_fraction_digits >= 0)
                    value = decimal_rounded(std::move(value), format.max_fraction_digits, format.rounding);
                std::string integer;
                std::string fraction;
                const std::string &digits = value.digits;
                if (value.scale <= 0) {
                    integer = digits + std::string(static_cast<usize>(-value.scale), '0');
                } else if (digits.size() > static_cast<usize>(value.scale)) {
                    integer = digits.substr(0, digits.size() - static_cast<usize>(value.scale));
                    fraction = digits.substr(digits.size() - static_cast<usize>(value.scale));
                } else {
                    integer = "0";
                    fraction = std::string(static_cast<usize>(value.scale) - digits.size(), '0') + digits;
                }
                const usize minimum = static_cast<usize>(std::max(format.min_fraction_digits, 0));
                while (fraction.size() > minimum && fraction.back() == '0')
                    fraction.pop_back();
                if (fraction.size() < minimum)
                    fraction.append(minimum - fraction.size(), '0');
                if (all_zero(integer) && all_zero(fraction))
                    value.negative = false;

                const bool group = !format.group_separator.empty() && format.primary_group > 0 &&
                                   integer.size() >= static_cast<usize>(format.primary_group) + std::max<usize>(format.min_grouping_digits, 1);
                const std::string_view separator = format.group_separator.cpp_string_view();
                const usize primary = format.primary_group;
                const usize secondary = format.secondary_group == 0 ? primary : format.secondary_group;
                for (usize i = 0; i < integer.size(); ++i) {
                    const usize remaining = integer.size() - i; // digits from i to the end
                    // A separator goes before position i when `remaining` is one of primary, primary + secondary, primary + 2 * secondary, ...
                    const bool boundary = remaining == primary || (remaining > primary && (remaining - primary) % secondary == 0);
                    if (group && i != 0 && boundary)
                        body.append(separator);
                    append_digit(body, integer[i], format.zero_digit);
                }
                if (!fraction.empty()) {
                    body.append(format.decimal_separator.cpp_string_view());
                    for (const char c : fraction)
                        append_digit(body, c, format.zero_digit);
                }
            }
            const bool zero_value = value.kind == Decimal::Kind::Finite && all_zero(value.digits);
            std::string out;
            if (value.negative && !zero_value) {
                switch (format.negative_style) {
                case NegativeStyle::Minus:
                    out.append(format.minus_sign.cpp_string_view()).append(body);
                    break;
                case NegativeStyle::Parentheses:
                    out.append("(").append(body).append(")");
                    break;
                case NegativeStyle::Trailing:
                    out.append(body).append(format.minus_sign.cpp_string_view());
                    break;
                }
            } else if (format.show_plus && !zero_value && value.kind != Decimal::Kind::NotANumber) {
                out.append(format.plus_sign.cpp_string_view()).append(body);
            } else {
                out = std::move(body);
            }
            return make(out);
        }

    } // namespace Detail

    // =======================================================================================================================================
    // Notations

    namespace {

        /// Plain number text for notation helpers: up to `max_fraction` digits, trailing zeros dropped.
        [[nodiscard]] std::string plain_text(f64 value, i32 max_fraction) {
            return format_number(value, NumberFormat::plain().with_fraction(0, max_fraction)).cpp_string();
        }

        /// How many integer digits the plain text of `value` has after rounding to `max_fraction` digits.
        [[nodiscard]] usize integer_digit_count(f64 value, i32 max_fraction) {
            const std::string text = plain_text(std::fabs(value), max_fraction);
            const usize point = text.find('.');
            return point == std::string::npos ? text.size() : point;
        }

    } // namespace

    UString format_percent_of(f64 part, f64 whole, i32 fraction_digits, const NumberFormat &format) {
        if (whole == 0.0)
            return make("\xE2\x80\x94");
        return format_percent(part / whole, fraction_digits, format);
    }

    UString format_permille(f64 ratio, i32 fraction_digits, const NumberFormat &format) {
        Detail::Decimal value = Detail::to_decimal(ratio);
        if (value.kind == Detail::Decimal::Kind::Finite)
            value.scale -= 3;
        NumberFormat shaped = fraction_digits >= 0 ? format.with_fraction(fraction_digits) : format;
        return Detail::render_decimal(std::move(value), shaped) + "\xE2\x80\xB0";
    }

    UString format_scientific(f64 value, i32 precision, bool uppercase) {
        std::string text = to_ustring(value, std::chars_format::scientific, precision).cpp_string();
        if (uppercase)
            for (char &c : text)
                if (c == 'e')
                    c = 'E';
        return make(text);
    }

    UString format_engineering(f64 value, i32 precision, bool uppercase) {
        if (value == 0.0 || !std::isfinite(value))
            return format_scientific(value, precision, uppercase);
        i32 exponent = static_cast<i32>(std::floor(std::log10(std::fabs(value))));
        i32 engineering = static_cast<i32>(std::floor(static_cast<f64>(exponent) / 3.0)) * 3;
        std::string mantissa;
        for (int attempt = 0; attempt < 2; ++attempt) {
            mantissa = to_ustring(value / std::pow(10.0, engineering), std::chars_format::fixed, std::max(precision, 0)).cpp_string();
            if (std::fabs(std::strtod(mantissa.c_str(), nullptr)) >= 1000.0)
                engineering += 3; // rounding carried into the next group of three
            else
                break;
        }
        const char sign = engineering < 0 ? '-' : '+';
        const std::string digits = std::to_string(std::abs(engineering));
        return make(mantissa + (uppercase ? 'E' : 'e') + sign + (digits.size() < 2 ? "0" : "") + digits);
    }

    UString format_si(f64 value, i32 fraction_digits, std::string_view unit, bool space) {
        static constexpr std::array<std::string_view, 21> prefixes{"q", "r", "y", "z", "a", "f", "p", "n", "\xC2\xB5", "m", "", "k", "M", "G", "T", "P", "E", "Z", "Y", "R", "Q"};
        std::string number;
        i32 index = 10;
        if (value == 0.0 || !std::isfinite(value)) {
            number = value == 0.0 ? "0" : to_ustring(value).cpp_string();
        } else {
            index = std::clamp(static_cast<i32>(std::floor(std::log10(std::fabs(value)) / 3.0)) + 10, 0, 20);
            f64 scaled = value / std::pow(10.0, (index - 10) * 3);
            if (integer_digit_count(scaled, fraction_digits) > 3 && index < 20) {
                ++index;
                scaled = value / std::pow(10.0, (index - 10) * 3);
            }
            number = plain_text(scaled, fraction_digits);
        }
        std::string out = number;
        const std::string_view prefix = prefixes[static_cast<usize>(index)];
        if (!prefix.empty() || !unit.empty()) {
            if (space)
                out += ' ';
            out += prefix;
            out += unit;
        }
        return make(out);
    }

    UString format_compact(f64 value, i32 fraction_digits, bool long_names) {
        static constexpr std::array<std::string_view, 7> short_names{"", "K", "M", "B", "T", "Qa", "Qi"};
        static constexpr std::array<std::string_view, 7> long_words{"", " thousand", " million", " billion", " trillion", " quadrillion", " quintillion"};
        if (!std::isfinite(value) || std::fabs(value) < 1000.0)
            return make(plain_text(value, fraction_digits));
        usize index = std::min<usize>(static_cast<usize>(std::floor(std::log10(std::fabs(value)) / 3.0)), 6);
        f64 scaled = value / std::pow(1000.0, static_cast<f64>(index));
        if (integer_digit_count(scaled, fraction_digits) > 3 && index < 6) {
            ++index;
            scaled = value / std::pow(1000.0, static_cast<f64>(index));
        }
        return make(plain_text(scaled, fraction_digits) + std::string{long_names ? long_words[index] : short_names[index]});
    }

    UString format_bytes(f64 bytes, ByteUnits units, i32 fraction_digits) {
        static constexpr std::array<std::string_view, 10> iec{"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB", "ZiB", "YiB", "RiB"};
        static constexpr std::array<std::string_view, 10> si{"B", "kB", "MB", "GB", "TB", "PB", "EB", "ZB", "YB", "RB"};
        static constexpr std::array<std::string_view, 10> jedec{"B", "KB", "MB", "GB", "TB", "PB", "EB", "ZB", "YB", "RB"};
        const f64 base = units == ByteUnits::Si ? 1000.0 : 1024.0;
        const auto &names = units == ByteUnits::Iec ? iec : units == ByteUnits::Si ? si : jedec;
        if (!std::isfinite(bytes))
            return make(to_ustring(bytes).cpp_string() + " B");
        const f64 magnitude = std::fabs(bytes);
        usize index = 0;
        f64 scaled = magnitude;
        while (scaled >= base && index + 1 < names.size()) {
            scaled /= base;
            ++index;
        }
        if (index > 0 && plain_text(scaled, fraction_digits) == plain_text(base, 0) && index + 1 < names.size()) {
            scaled /= base;
            ++index;
        }
        const std::string number = index == 0 ? plain_text(scaled, 0) : plain_text(scaled, fraction_digits);
        return make((bytes < 0 ? "-" : "") + number + " " + std::string{names[index]});
    }

    UString format_bitrate(f64 bits_per_second, i32 fraction_digits) {
        return format_si(bits_per_second, fraction_digits, "bit/s");
    }

    UString format_frequency(f64 hertz, i32 fraction_digits) {
        return format_si(hertz, fraction_digits, "Hz");
    }

    // =======================================================================================================================================
    // Ordinals, roman numerals, words

    std::string_view ordinal_suffix(std::string_view digits) noexcept {
        if (digits.empty())
            return "th";
        const char last = digits.back();
        const char tens = digits.size() >= 2 ? digits[digits.size() - 2] : '0';
        if (tens == '1')
            return "th";
        return last == '1' ? "st" : last == '2' ? "nd" : last == '3' ? "rd" : "th";
    }

    UString format_roman(u32 value, bool lowercase) {
        if (value < 1 || value > 3999)
            throw std::out_of_range{"format_roman: roman numerals cover 1..3999"};
        static constexpr std::array<std::pair<u32, std::string_view>, 13> table{{{1000, "M"}, {900, "CM"}, {500, "D"}, {400, "CD"}, {100, "C"}, {90, "XC"}, {50, "L"},
                                                                                 {40, "XL"}, {10, "X"}, {9, "IX"}, {5, "V"}, {4, "IV"}, {1, "I"}}};
        std::string out;
        for (const auto &[amount, symbol] : table)
            while (value >= amount) {
                out += symbol;
                value -= amount;
            }
        if (lowercase)
            for (char &c : out)
                c = static_cast<char>(c + 32);
        return make(out);
    }

    std::expected<u32, ParseError> parse_roman(const ustr &text) {
        const std::string_view bytes = text.cpp_string_view();
        if (bytes.empty())
            return std::unexpected{ParseError::Empty};
        const auto value_of = [](char c) -> u32 {
            switch (c >= 'a' && c <= 'z' ? c - 32 : c) {
            case 'I': return 1;
            case 'V': return 5;
            case 'X': return 10;
            case 'L': return 50;
            case 'C': return 100;
            case 'D': return 500;
            case 'M': return 1000;
            default: return 0;
            }
        };
        u32 total = 0;
        for (usize i = 0; i < bytes.size(); ++i) {
            const u32 current = value_of(bytes[i]);
            if (current == 0)
                return std::unexpected{ParseError::InvalidDigit};
            const u32 next = i + 1 < bytes.size() ? value_of(bytes[i + 1]) : 0;
            total += current < next ? static_cast<u32>(0) - current : current;
        }
        if (total < 1 || total > 3999 || format_roman(total, false).cpp_string_view() != ascii_to_upper(bytes).cpp_string_view())
            return std::unexpected{ParseError::InvalidDigit}; // not the canonical spelling (IIII, VX, ...)
        return total;
    }

    namespace Detail {

        UString words_from_digits(std::string_view signed_digits, bool ordinal) {
            static constexpr std::array<std::string_view, 20> small{"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                                                    "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
            static constexpr std::array<std::string_view, 10> tens{"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
            static constexpr std::array<std::string_view, 26> scales{"", "thousand", "million", "billion", "trillion", "quadrillion", "quintillion", "sextillion",
                                                                     "septillion", "octillion", "nonillion", "decillion", "undecillion", "duodecillion",
                                                                     "tredecillion", "quattuordecillion", "quindecillion", "sexdecillion", "septendecillion",
                                                                     "octodecillion", "novemdecillion", "vigintillion", "unvigintillion", "duovigintillion",
                                                                     "tresvigintillion", "quattuorvigintillion"};
            const bool negative = signed_digits.starts_with('-');
            std::string digits{negative ? signed_digits.substr(1) : signed_digits};
            strip_leading_zeros(digits);
            std::string out;
            if (digits == "0") {
                out = "zero";
            } else {
                const usize groups = (digits.size() + 2) / 3;
                if (groups > scales.size())
                    throw std::length_error{"format_words: the number has more than 78 digits"};
                std::vector<std::string> parts;
                for (usize g = groups; g-- > 0;) {
                    const usize end = digits.size() - g * 3;
                    const usize begin = end >= 3 ? end - 3 : 0;
                    const u32 chunk = static_cast<u32>(std::stoul(digits.substr(begin, end - begin)));
                    if (chunk == 0)
                        continue;
                    std::string words;
                    const u32 hundreds = chunk / 100;
                    const u32 rest = chunk % 100;
                    if (hundreds != 0)
                        words = std::string{small[hundreds]} + " hundred";
                    if (rest != 0) {
                        if (!words.empty())
                            words += ' ';
                        if (rest < 20) {
                            words += small[rest];
                        } else {
                            words += tens[rest / 10];
                            if (rest % 10 != 0)
                                words += "-" + std::string{small[rest % 10]};
                        }
                    }
                    if (g != 0)
                        words += " " + std::string{scales[g]};
                    parts.push_back(std::move(words));
                }
                for (usize i = 0; i < parts.size(); ++i)
                    out += (i == 0 ? "" : " ") + parts[i];
            }
            if (ordinal) {
                const usize cut = out.find_last_of(" -");
                const std::string head = cut == std::string::npos ? std::string{} : out.substr(0, cut + 1);
                std::string last = cut == std::string::npos ? out : out.substr(cut + 1);
                static constexpr std::array<std::pair<std::string_view, std::string_view>, 7> irregular{
                    {{"one", "first"}, {"two", "second"}, {"three", "third"}, {"five", "fifth"}, {"eight", "eighth"}, {"nine", "ninth"}, {"twelve", "twelfth"}}};
                bool done = false;
                for (const auto &[cardinal, ordinal_word] : irregular)
                    if (last == cardinal) {
                        last = ordinal_word;
                        done = true;
                    }
                if (!done)
                    last = last.ends_with('y') ? last.substr(0, last.size() - 1) + "ieth" : last + "th";
                out = head + last;
            }
            return make((negative && digits != "0" ? "minus " : "") + out);
        }

    } // namespace Detail

    // =======================================================================================================================================
    // Integer and float styles

    UString format_integer_digits(std::string_view signed_digits, const IntegerStyle &style) {
        if (style.base < 2 || style.base > 36)
            throw std::invalid_argument{"format_integer: the base must be 2..36"};
        const bool negative = signed_digits.starts_with('-');
        std::string decimal{negative ? signed_digits.substr(1) : signed_digits};
        Detail::strip_leading_zeros(decimal);
        std::string digits;
        if (style.base == 10) {
            digits = decimal;
        } else {
            // Repeated long division of the decimal digits by the base.
            std::vector<u8> number;
            for (const char c : decimal)
                number.push_back(static_cast<u8>(c - '0'));
            const char *alphabet = style.uppercase ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ" : "0123456789abcdefghijklmnopqrstuvwxyz";
            while (!(number.size() == 1 && number[0] == 0) && !number.empty()) {
                u32 remainder = 0;
                std::vector<u8> quotient;
                for (const u8 d : number) {
                    const u32 current = remainder * 10 + d;
                    const u8 q = static_cast<u8>(current / static_cast<u32>(style.base));
                    remainder = current % static_cast<u32>(style.base);
                    if (!quotient.empty() || q != 0)
                        quotient.push_back(q);
                }
                digits.push_back(alphabet[remainder]);
                number = std::move(quotient);
            }
            if (digits.empty())
                digits = "0";
            std::ranges::reverse(digits);
        }
        if (style.min_digits > 0 && digits.size() < static_cast<usize>(style.min_digits))
            digits.insert(0, static_cast<usize>(style.min_digits) - digits.size(), '0');
        std::string grouped;
        if (style.group_size > 0) {
            const std::string separator = to_ustring(style.separator).cpp_string();
            for (usize i = 0; i < digits.size(); ++i) {
                if (i != 0 && (digits.size() - i) % static_cast<usize>(style.group_size) == 0)
                    grouped += separator;
                grouped += digits[i];
            }
        } else {
            grouped = digits;
        }
        std::string prefix;
        if (style.prefix && (style.base == 16 || style.base == 2 || style.base == 8))
            prefix = style.base == 16 ? "0x" : style.base == 2 ? "0b" : "0o";
        const bool zero = Detail::all_zero(decimal);
        const std::string sign = negative && !zero ? "-" : (style.show_plus && !zero ? "+" : "");
        UString text = make(sign + prefix + grouped);
        if (style.width > 0)
            return style.left_align ? pad_end(text, static_cast<usize>(style.width), style.fill) : pad_start(text, static_cast<usize>(style.width), style.fill);
        return text;
    }

    UString format_float(f64 value, const FloatStyle &style) {
        std::string text = to_ustring(value, style.format, style.precision).cpp_string();
        if (style.show_point && std::isfinite(value) && text.find('.') == std::string::npos) {
            const usize at = text.find_first_of("epEP");
            if (at == std::string::npos)
                text += '.';
            else
                text.insert(at, ".");
        }
        if (style.uppercase)
            for (char &c : text)
                if (c >= 'a' && c <= 'z')
                    c = static_cast<char>(c - 32);
        if (style.show_plus && !text.starts_with('-') && !std::isnan(value))
            text.insert(0, "+");
        UString result = make(text);
        if (style.width > 0)
            return style.left_align ? pad_end(result, static_cast<usize>(style.width), style.fill) : pad_start(result, static_cast<usize>(style.width), style.fill);
        return result;
    }

    UString format_hex_float(f64 value) {
        if (!std::isfinite(value))
            return to_ustring(value);
        std::string text = to_ustring(value, std::chars_format::hex).cpp_string();
        const usize at = text.starts_with('-') ? 1 : 0;
        text.insert(at, "0x");
        return make(text);
    }

    // =======================================================================================================================================
    // Money

    u64 Currency::minor_per_major() const noexcept {
        u64 result = 1;
        for (u8 i = 0; i < minor_digits; ++i)
            result *= 10;
        return result;
    }

    namespace Currencies {
        const Currency *find(std::string_view code) noexcept {
            static constexpr const Currency *all[] = {&USD, &EUR, &GBP, &JPY, &CNY, &INR, &KRW, &CHF, &CAD, &AUD, &NZD, &HKD, &SGD, &MXN, &BRL,
                                                      &RUB, &SEK, &NOK, &DKK, &PLN, &CZK, &TRY, &ZAR, &ILS, &AED, &SAR, &THB, &KWD, &BHD, &BTC};
            for (const Currency *currency : all) {
                const std::string_view candidate{currency->code};
                if (candidate.size() != code.size())
                    continue;
                bool same = true;
                for (usize i = 0; i < code.size(); ++i)
                    same = same && (code[i] >= 'a' && code[i] <= 'z' ? code[i] - 32 : code[i]) == candidate[i];
                if (same)
                    return currency;
            }
            return nullptr;
        }
    } // namespace Currencies

    namespace Detail {

        UString format_money_digits(std::string_view signed_digits, const Currency &currency, const MoneyFormat &format) {
            const bool negative = signed_digits.starts_with('-');
            Decimal amount;
            amount.digits = std::string{negative ? signed_digits.substr(1) : signed_digits};
            strip_leading_zeros(amount.digits);
            amount.scale = currency.minor_digits;
            const bool zero = all_zero(amount.digits);
            const bool whole = amount.digits.size() <= currency.minor_digits ? zero : all_zero(std::string_view{amount.digits}.substr(amount.digits.size() - currency.minor_digits));
            NumberFormat number = format.number;
            const i32 decimals = (format.hide_zero_minor && whole) ? 0 : currency.minor_digits;
            number = number.with_fraction(decimals, decimals);
            number.negative_style = NegativeStyle::Minus;
            number.show_plus = false;
            const std::string body = render_decimal(amount, number).cpp_string();

            const bool one = amount.digits == std::string{"1"} + std::string(currency.minor_digits, '0');
            std::string symbol;
            switch (format.display) {
            case MoneyDisplay::Symbol:
                symbol = currency.symbol;
                break;
            case MoneyDisplay::Code:
                symbol = currency.code;
                break;
            case MoneyDisplay::Name:
                symbol = one ? currency.major_name : currency.major_plural;
                break;
            case MoneyDisplay::None:
                break;
            }
            const SymbolPlacement placement = format.display == MoneyDisplay::Name ? SymbolPlacement::After : format.placement.value_or(currency.placement);
            const bool spaced = currency.spaced || format.display == MoneyDisplay::Code || format.display == MoneyDisplay::Name;
            const std::string_view minus = format.number.minus_sign.cpp_string_view();
            const bool show_minus = negative && !zero;
            std::string composed;
            if (symbol.empty()) {
                composed = (show_minus && format.negative == MoneyNegative::MinusAfterSymbol ? std::string{minus} : std::string{}) + body;
            } else if (placement == SymbolPlacement::Before) {
                composed = symbol + (spaced ? " " : "") + (show_minus && format.negative == MoneyNegative::MinusAfterSymbol ? std::string{minus} : std::string{}) + body;
            } else {
                composed = (show_minus && format.negative == MoneyNegative::MinusAfterSymbol ? std::string{minus} : std::string{}) + body + (spaced ? " " : "") + symbol;
            }
            std::string out;
            if (show_minus) {
                switch (format.negative) {
                case MoneyNegative::MinusBefore:
                    out = std::string{minus} + composed;
                    break;
                case MoneyNegative::MinusAfterSymbol:
                    out = composed;
                    break;
                case MoneyNegative::Parentheses:
                    out = "(" + composed + ")";
                    break;
                case MoneyNegative::Trailing:
                    out = composed + std::string{minus};
                    break;
                }
            } else if (format.show_plus && !zero) {
                out = std::string{format.number.plus_sign.cpp_string_view()} + composed;
            } else {
                out = composed;
            }
            return make(out);
        }

        UString money_words_digits(std::string_view signed_digits, const Currency &currency) {
            const bool negative = signed_digits.starts_with('-');
            std::string digits{negative ? signed_digits.substr(1) : signed_digits};
            strip_leading_zeros(digits);
            const usize decimals = currency.minor_digits;
            if (digits.size() <= decimals)
                digits.insert(0, decimals + 1 - digits.size(), '0');
            std::string major = digits.substr(0, digits.size() - decimals);
            std::string minor = digits.substr(digits.size() - decimals);
            strip_leading_zeros(major);
            strip_leading_zeros(minor);
            const bool has_major = major != "0";
            const bool has_minor = decimals > 0 && minor != "0";
            std::string out = negative && (has_major || has_minor) ? "minus " : "";
            if (has_major || !has_minor)
                out += words_from_digits(major, false).cpp_string() + " " + (major == "1" ? currency.major_name : currency.major_plural);
            if (has_minor)
                out += std::string{has_major ? " and " : ""} + words_from_digits(minor, false).cpp_string() + " " + (minor == "1" ? currency.minor_name : currency.minor_plural);
            return make(out);
        }

        std::expected<std::string, ParseError> parse_money_digits(std::string_view text, const Currency &currency, const NumberFormat &format) {
            std::u32string scalars = to_scalars(text);
            const auto trim_spaces = [&] {
                while (!scalars.empty() && is_whitespace(scalars.front()))
                    scalars.erase(scalars.begin());
                while (!scalars.empty() && is_whitespace(scalars.back()))
                    scalars.pop_back();
            };
            trim_spaces();
            if (scalars.empty())
                return std::unexpected{ParseError::Empty};
            bool negative = false;
            if (scalars.size() >= 2 && scalars.front() == U'(' && scalars.back() == U')') {
                negative = true;
                scalars = scalars.substr(1, scalars.size() - 2);
                trim_spaces();
            }
            const std::u32string minus = to_scalars(format.minus_sign.cpp_string_view());
            const std::u32string plus = to_scalars(format.plus_sign.cpp_string_view());
            const std::u32string symbol = to_scalars(currency.symbol);
            const std::u32string code = to_scalars(currency.code);
            const auto strip_prefix = [&](const std::u32string &mark) {
                if (!mark.empty() && scalars.starts_with(mark)) {
                    scalars.erase(0, mark.size());
                    trim_spaces();
                    return true;
                }
                return false;
            };
            const auto strip_suffix = [&](const std::u32string &mark) {
                if (!mark.empty() && scalars.ends_with(mark)) {
                    scalars.erase(scalars.size() - mark.size());
                    trim_spaces();
                    return true;
                }
                return false;
            };
            const auto strip_sign = [&] {
                if (strip_prefix(minus) || strip_prefix(U"-") || strip_prefix(U"−"))
                    negative = true;
                else
                    strip_prefix(plus) || strip_prefix(U"+");
                if (strip_suffix(minus) || strip_suffix(U"-") || strip_suffix(U"−"))
                    negative = true;
            };
            strip_sign();
            if (!strip_prefix(symbol) && !strip_prefix(code)) {
                if (!strip_suffix(symbol))
                    strip_suffix(code);
            }
            strip_sign();
            if (scalars.empty())
                return std::unexpected{ParseError::InvalidDigit};
            const std::u32string group = to_scalars(format.group_separator.cpp_string_view());
            const std::u32string decimal = to_scalars(format.decimal_separator.cpp_string_view());
            std::string integer;
            std::string fraction;
            bool in_fraction = false;
            for (usize i = 0; i < scalars.size();) {
                if (!decimal.empty() && scalars.compare(i, decimal.size(), decimal) == 0) {
                    if (in_fraction)
                        return std::unexpected{ParseError::InvalidDigit};
                    in_fraction = true;
                    i += decimal.size();
                    continue;
                }
                if (!in_fraction && !group.empty() && scalars.compare(i, group.size(), group) == 0) {
                    i += group.size();
                    continue;
                }
                if (!in_fraction && is_whitespace(scalars[i]) && (group == U" " || group == U" " || group == U" " || group == U" ")) {
                    ++i;
                    continue;
                }
                const char32_t c = scalars[i];
                char digit = 0;
                if (c >= U'0' && c <= U'9')
                    digit = static_cast<char>(c);
                else if (format.zero_digit != U'0' && c >= format.zero_digit && c < format.zero_digit + 10)
                    digit = static_cast<char>('0' + (c - format.zero_digit));
                else
                    return std::unexpected{ParseError::InvalidDigit};
                (in_fraction ? fraction : integer).push_back(digit);
                ++i;
            }
            if (integer.empty() && fraction.empty())
                return std::unexpected{ParseError::InvalidDigit};
            if (fraction.size() > currency.minor_digits) {
                if (!all_zero(std::string_view{fraction}.substr(currency.minor_digits)))
                    return std::unexpected{ParseError::OutOfRange}; // finer than the currency's smallest unit
                fraction.resize(currency.minor_digits);
            }
            fraction.append(currency.minor_digits - fraction.size(), '0');
            std::string digits = integer + fraction;
            strip_leading_zeros(digits);
            return (negative && digits != "0" ? "-" : "") + digits;
        }

    } // namespace Detail

    // =======================================================================================================================================
    // Time

    namespace {

        struct Parts {
            bool negative = false;
            u128 days = 0, hours = 0, minutes = 0, seconds = 0;
            u32 nanos = 0;
            u128 total_nanos = 0;
        };

        [[nodiscard]] std::string trimmed_fraction(u32 nanos, i32 digits) {
            std::string text = std::to_string(nanos);
            text.insert(0, 9 - text.size(), '0');
            text.resize(static_cast<usize>(std::clamp(digits, 0, 9)));
            while (!text.empty() && text.back() == '0')
                text.pop_back();
            return text;
        }

        [[nodiscard]] Parts split_duration(f64 seconds, i32 fraction_digits, bool granular) {
            Parts p;
            p.negative = seconds < 0;
            f64 nanos = std::round(std::fabs(seconds) * 1e9);
            u128 total = static_cast<u128>(std::min(nanos, 3.0e38));
            if (granular && total >= 1000000000u) {
                u128 unit = 1;
                for (i32 i = std::clamp(fraction_digits, 0, 9); i < 9; ++i)
                    unit *= 10;
                total = (total + unit / 2) / unit * unit; // round to the digits that will be shown
            }
            p.total_nanos = total;
            p.nanos = static_cast<u32>(total % 1000000000u);
            u128 whole = total / 1000000000u;
            p.seconds = whole % 60;
            whole /= 60;
            p.minutes = whole % 60;
            whole /= 60;
            p.hours = whole % 24;
            p.days = whole / 24;
            return p;
        }

        [[nodiscard]] std::string u128_text(u128 value) {
            return to_ustring(value).cpp_string();
        }

    } // namespace

    UString format_duration(f64 seconds, DurationStyle style, i32 fraction_digits, i32 max_units) {
        if (!std::isfinite(seconds))
            return to_ustring(seconds);
        const Parts p = split_duration(seconds, fraction_digits, true);
        const std::string sign = p.negative && p.total_nanos != 0 ? "-" : "";
        if (style == DurationStyle::Clock) {
            const u128 hours = p.days * 24 + p.hours;
            std::string hour_text = u128_text(hours);
            if (hour_text.size() < 2)
                hour_text.insert(0, "0");
            std::string text = sign + hour_text + ":" + (p.minutes < 10 ? "0" : "") + u128_text(p.minutes) + ":" + (p.seconds < 10 ? "0" : "") + u128_text(p.seconds);
            if (fraction_digits > 0) {
                std::string fraction = std::to_string(p.nanos);
                fraction.insert(0, 9 - fraction.size(), '0');
                fraction.resize(static_cast<usize>(std::min(fraction_digits, 9)));
                text += "." + fraction;
            }
            return make(text);
        }
        if (style == DurationStyle::Iso8601) {
            std::string text = sign + "P";
            if (p.days != 0)
                text += u128_text(p.days) + "D";
            std::string time;
            if (p.hours != 0)
                time += u128_text(p.hours) + "H";
            if (p.minutes != 0)
                time += u128_text(p.minutes) + "M";
            const std::string fraction = trimmed_fraction(p.nanos, fraction_digits);
            if (p.seconds != 0 || !fraction.empty() || (p.days == 0 && time.empty()))
                time += u128_text(p.seconds) + (fraction.empty() ? "" : "." + fraction) + "S";
            if (!time.empty())
                text += "T" + time;
            return make(text);
        }
        const bool long_form = style == DurationStyle::Long;
        if (p.total_nanos < 1000000000u && p.total_nanos != 0) {
            const bool milli = p.total_nanos >= 1000000u;
            const bool micro = !milli && p.total_nanos >= 1000u;
            const u128 unit = milli ? 1000000u : micro ? 1000u : 1u;
            std::string number = u128_text(p.total_nanos / unit);
            if (unit > 1) {
                std::string fraction = u128_text(p.total_nanos % unit);
                fraction.insert(0, (milli ? 6 : 3) - fraction.size(), '0');
                while (!fraction.empty() && fraction.back() == '0')
                    fraction.pop_back();
                if (!fraction.empty())
                    number += "." + fraction;
            }
            const bool singular = number == "1";
            const std::string name = long_form ? std::string{" "} + (milli ? "millisecond" : micro ? "microsecond" : "nanosecond") + (singular ? "" : "s")
                                               : std::string{milli ? "ms" : micro ? "\xC2\xB5s" : "ns"};
            return make(sign + number + name);
        }
        struct Part {
            std::string number;
            std::string_view compact;
            std::string_view singular;
            std::string_view plural;
        };
        std::vector<Part> parts;
        if (p.days != 0)
            parts.push_back({u128_text(p.days), "d", "day", "days"});
        if (p.hours != 0)
            parts.push_back({u128_text(p.hours), "h", "hour", "hours"});
        if (p.minutes != 0)
            parts.push_back({u128_text(p.minutes), "m", "minute", "minutes"});
        const std::string fraction = trimmed_fraction(p.nanos, fraction_digits);
        if (p.seconds != 0 || !fraction.empty() || parts.empty())
            parts.push_back({u128_text(p.seconds) + (fraction.empty() ? "" : "." + fraction), "s", "second", "seconds"});
        if (max_units > 0 && parts.size() > static_cast<usize>(max_units))
            parts.resize(static_cast<usize>(max_units));
        std::vector<std::string> texts;
        for (const Part &part : parts)
            texts.push_back(long_form ? part.number + " " + std::string{part.number == "1" ? part.singular : part.plural} : part.number + std::string{part.compact});
        if (long_form)
            return make(sign + format_list(texts, ListStyle::And, false).cpp_string());
        std::string joined = sign;
        for (usize i = 0; i < texts.size(); ++i)
            joined += (i == 0 ? "" : " ") + texts[i];
        return make(joined);
    }

    UString format_relative_time(f64 seconds_from_now) {
        const f64 magnitude = std::fabs(seconds_from_now);
        if (!(magnitude >= 5.0))
            return make("just now");
        const bool future = seconds_from_now > 0;
        struct Unit {
            f64 seconds;
            std::string_view singular;
            std::string_view plural;
        };
        static constexpr std::array<Unit, 7> units{{{1, "second", "seconds"}, {60, "minute", "minutes"}, {3600, "hour", "hours"}, {86400, "day", "days"},
                                                    {604800, "week", "weeks"}, {2629746, "month", "months"}, {31556952, "year", "years"}}};
        usize index = 0;
        for (usize i = 1; i < units.size(); ++i)
            if (magnitude >= units[i].seconds)
                index = i;
        const u64 count = static_cast<u64>(std::max(1.0, std::floor(magnitude / units[index].seconds)));
        if (index == 3 && count == 1)
            return make(future ? "tomorrow" : "yesterday");
        const std::string phrase = std::to_string(count) + " " + std::string{count == 1 ? units[index].singular : units[index].plural};
        return make(future ? "in " + phrase : phrase + " ago");
    }

    std::optional<std::tm> parse_time(std::string_view text, std::string_view pattern) {
        std::tm result{};
        std::istringstream stream{std::string{text}};
        stream >> std::get_time(&result, std::string{pattern}.c_str());
        if (stream.fail())
            return std::nullopt;
        return result;
    }

    // =======================================================================================================================================
    // Words, lists, identifiers

    UString pluralize(u64 count, std::string_view singular, std::string_view plural) {
        if (count == 1)
            return make(singular);
        if (!plural.empty())
            return make(plural);
        std::string word{singular};
        const auto ends = [&](std::string_view suffix) { return word.ends_with(suffix); };
        const auto vowel = [](char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u'; };
        if (ends("s") || ends("x") || ends("z") || ends("ch") || ends("sh"))
            word += "es";
        else if (word.size() >= 2 && word.back() == 'y' && !vowel(word[word.size() - 2]))
            word = word.substr(0, word.size() - 1) + "ies";
        else
            word += "s";
        return make(word);
    }

    UString format_count(u64 count, std::string_view singular, std::string_view plural, const NumberFormat &format) {
        return format_number(count, format) + " " + pluralize(count, singular, plural);
    }

    UString format_bool(bool value, BoolStyle style, bool capitalized) {
        std::string text;
        switch (style) {
        case BoolStyle::TrueFalse:
            text = value ? "true" : "false";
            break;
        case BoolStyle::YesNo:
            text = value ? "yes" : "no";
            break;
        case BoolStyle::OnOff:
            text = value ? "on" : "off";
            break;
        case BoolStyle::OneZero:
            text = value ? "1" : "0";
            break;
        case BoolStyle::CheckCross:
            return make(value ? "\xE2\x9C\x93" : "\xE2\x9C\x97");
        case BoolStyle::Enabled:
            text = value ? "enabled" : "disabled";
            break;
        }
        if (capitalized && !text.empty() && text[0] >= 'a' && text[0] <= 'z')
            text[0] = static_cast<char>(text[0] - 32);
        return make(text);
    }

    UString format_pointer(const void *pointer) {
        return uformat("{}", pointer);
    }

    UString format_ipv4(u32 address) {
        return uformat("{}.{}.{}.{}", (address >> 24) & 0xFF, (address >> 16) & 0xFF, (address >> 8) & 0xFF, address & 0xFF);
    }

    UString format_mac(std::span<const u8, 6> bytes, char32_t separator, bool uppercase) {
        const std::string glue = to_ustring(separator).cpp_string();
        std::string out;
        for (usize i = 0; i < 6; ++i) {
            if (i != 0)
                out += glue;
            out += uppercase ? std::format("{:02X}", bytes[i]) : std::format("{:02x}", bytes[i]);
        }
        return make(out);
    }

    UString format_uuid(std::span<const u8, 16> bytes, bool uppercase) {
        std::string out;
        for (usize i = 0; i < 16; ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10)
                out += '-';
            out += uppercase ? std::format("{:02X}", bytes[i]) : std::format("{:02x}", bytes[i]);
        }
        return make(out);
    }

    UString hexdump(std::span<const u8> bytes, usize bytes_per_line) {
        if (bytes_per_line == 0)
            bytes_per_line = 16;
        std::string out;
        for (usize line = 0; line < bytes.size(); line += bytes_per_line) {
            out += std::format("{:08x}  ", line);
            const usize count = std::min(bytes_per_line, bytes.size() - line);
            for (usize i = 0; i < bytes_per_line; ++i) {
                if (i < count)
                    out += std::format("{:02x} ", bytes[line + i]);
                else
                    out += "   ";
                if (i % 8 == 7 && i + 1 != bytes_per_line)
                    out += ' ';
            }
            out += " |";
            for (usize i = 0; i < count; ++i) {
                const u8 b = bytes[line + i];
                out += (b >= 0x20 && b < 0x7F) ? static_cast<char>(b) : '.';
            }
            out += "|\n";
        }
        return make(out);
    }

    // =======================================================================================================================================
    // Escaping and encodings

    std::optional<UString> unquoted(std::string_view text, char32_t delimiter, char32_t escape) {
        const std::u32string scalars = to_scalars(text);
        if (scalars.size() < 2 || scalars.front() != delimiter || scalars.back() != delimiter)
            return std::nullopt;
        std::u32string out;
        for (usize i = 1; i + 1 < scalars.size(); ++i) {
            if (scalars[i] == escape) {
                if (i + 2 >= scalars.size())
                    return std::nullopt; // escape with nothing after it before the closing quote
                ++i;
            } else if (scalars[i] == delimiter) {
                return std::nullopt; // an unescaped delimiter ends the string early
            }
            out.push_back(scalars[i]);
        }
        return make(from_scalars(out));
    }

    namespace {

        [[nodiscard]] int hex_value(char32_t c) noexcept {
            if (c >= U'0' && c <= U'9')
                return static_cast<int>(c - U'0');
            if (c >= U'a' && c <= U'f')
                return static_cast<int>(c - U'a') + 10;
            if (c >= U'A' && c <= U'F')
                return static_cast<int>(c - U'A') + 10;
            return -1;
        }

        /// `count` hex digits at `scalars[at...]`; -1 if they are not.
        [[nodiscard]] i64 hex_run(const std::u32string &scalars, usize at, usize count) {
            if (at + count > scalars.size())
                return -1;
            i64 value = 0;
            for (usize i = 0; i < count; ++i) {
                const int digit = hex_value(scalars[at + i]);
                if (digit < 0)
                    return -1;
                value = value * 16 + digit;
            }
            return value;
        }

    } // namespace

    UString escape_c(std::string_view text, bool ascii_only) {
        std::string out;
        for (const char32_t c : to_scalars(text)) {
            switch (c) {
            case U'\\': out += "\\\\"; break;
            case U'"': out += "\\\""; break;
            case U'\n': out += "\\n"; break;
            case U'\t': out += "\\t"; break;
            case U'\r': out += "\\r"; break;
            case U'\a': out += "\\a"; break;
            case U'\b': out += "\\b"; break;
            case U'\f': out += "\\f"; break;
            case U'\v': out += "\\v"; break;
            default:
                if (c < 0x20 || c == 0x7F)
                    out += std::format("\\x{:02x}", static_cast<u32>(c));
                else if (c >= 0x80 && ascii_only)
                    out += c <= 0xFFFF ? std::format("\\u{:04x}", static_cast<u32>(c)) : std::format("\\U{:08x}", static_cast<u32>(c));
                else
                    put_scalar(out, c);
            }
        }
        return make(out);
    }

    std::optional<UString> unescape_c(std::string_view text) {
        const std::u32string scalars = to_scalars(text);
        std::u32string out;
        for (usize i = 0; i < scalars.size(); ++i) {
            if (scalars[i] != U'\\') {
                out.push_back(scalars[i]);
                continue;
            }
            if (++i >= scalars.size())
                return std::nullopt;
            const char32_t e = scalars[i];
            switch (e) {
            case U'n': out.push_back(U'\n'); break;
            case U't': out.push_back(U'\t'); break;
            case U'r': out.push_back(U'\r'); break;
            case U'a': out.push_back(U'\a'); break;
            case U'b': out.push_back(U'\b'); break;
            case U'f': out.push_back(U'\f'); break;
            case U'v': out.push_back(U'\v'); break;
            case U'\\': case U'"': case U'\'': case U'?': out.push_back(e); break;
            case U'x': {
                i64 value = -1;
                usize digits = 0;
                for (usize n = 2; n >= 1 && value < 0; --n)
                    if ((value = hex_run(scalars, i + 1, n)) >= 0)
                        digits = n;
                if (value < 0)
                    return std::nullopt;
                out.push_back(static_cast<char32_t>(value));
                i += digits;
                break;
            }
            case U'u': case U'U': {
                const usize n = e == U'u' ? 4 : 8;
                const i64 value = hex_run(scalars, i + 1, n);
                if (value < 0 || !valid_scalar(static_cast<char32_t>(value)))
                    return std::nullopt;
                out.push_back(static_cast<char32_t>(value));
                i += n;
                break;
            }
            default:
                if (e >= U'0' && e <= U'7') { // up to three octal digits
                    u32 value = static_cast<u32>(e - U'0');
                    for (int n = 0; n < 2 && i + 1 < scalars.size() && scalars[i + 1] >= U'0' && scalars[i + 1] <= U'7'; ++n)
                        value = value * 8 + static_cast<u32>(scalars[++i] - U'0');
                    out.push_back(static_cast<char32_t>(value));
                } else {
                    return std::nullopt;
                }
            }
        }
        for (const char32_t c : out)
            if (!valid_scalar(c))
                return std::nullopt; // NUL or a surrogate cannot be text
        return make(from_scalars(out));
    }

    UString escape_json(std::string_view text) {
        std::string out;
        for (const char32_t c : to_scalars(text)) {
            switch (c) {
            case U'"': out += "\\\""; break;
            case U'\\': out += "\\\\"; break;
            case U'\b': out += "\\b"; break;
            case U'\f': out += "\\f"; break;
            case U'\n': out += "\\n"; break;
            case U'\r': out += "\\r"; break;
            case U'\t': out += "\\t"; break;
            default:
                if (c < 0x20)
                    out += std::format("\\u{:04x}", static_cast<u32>(c));
                else
                    put_scalar(out, c);
            }
        }
        return make(out);
    }

    UString json_quote(std::string_view text) {
        return make("\"" + escape_json(text).cpp_string() + "\"");
    }

    std::optional<UString> unescape_json(std::string_view text) {
        const std::u32string scalars = to_scalars(text);
        std::u32string out;
        for (usize i = 0; i < scalars.size(); ++i) {
            if (scalars[i] != U'\\') {
                out.push_back(scalars[i]);
                continue;
            }
            if (++i >= scalars.size())
                return std::nullopt;
            switch (scalars[i]) {
            case U'"': out.push_back(U'"'); break;
            case U'\\': out.push_back(U'\\'); break;
            case U'/': out.push_back(U'/'); break;
            case U'b': out.push_back(U'\b'); break;
            case U'f': out.push_back(U'\f'); break;
            case U'n': out.push_back(U'\n'); break;
            case U'r': out.push_back(U'\r'); break;
            case U't': out.push_back(U'\t'); break;
            case U'u': {
                i64 unit = hex_run(scalars, i + 1, 4);
                if (unit < 0)
                    return std::nullopt;
                i += 4;
                if (unit >= 0xD800 && unit <= 0xDBFF) { // high surrogate: a low one must follow
                    if (i + 2 >= scalars.size() || scalars[i + 1] != U'\\' || scalars[i + 2] != U'u')
                        return std::nullopt;
                    const i64 low = hex_run(scalars, i + 3, 4);
                    if (low < 0xDC00 || low > 0xDFFF)
                        return std::nullopt;
                    unit = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                    i += 6;
                } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                    return std::nullopt;
                }
                if (!valid_scalar(static_cast<char32_t>(unit)))
                    return std::nullopt;
                out.push_back(static_cast<char32_t>(unit));
                break;
            }
            default:
                return std::nullopt;
            }
        }
        return make(from_scalars(out));
    }

    UString escape_html(std::string_view text) {
        std::string out;
        for (const char c : text) {
            switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c;
            }
        }
        return make(out);
    }

    UString unescape_html(std::string_view text) {
        static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> named{
            {{"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", "\xC2\xA0"}, {"copy", "\xC2\xA9"}, {"reg", "\xC2\xAE"},
             {"hellip", "\xE2\x80\xA6"}, {"mdash", "\xE2\x80\x94"}, {"ndash", "\xE2\x80\x93"}, {"euro", "\xE2\x82\xAC"}}};
        std::string out;
        for (usize i = 0; i < text.size(); ++i) {
            if (text[i] != '&') {
                out += text[i];
                continue;
            }
            const usize end = text.find(';', i);
            if (end == std::string_view::npos || end - i > 10) {
                out += text[i];
                continue;
            }
            const std::string_view entity = text.substr(i + 1, end - i - 1);
            std::string replacement;
            if (entity.starts_with('#') && entity.size() > 1) {
                const bool hex = entity[1] == 'x' || entity[1] == 'X';
                const std::string_view digits = entity.substr(hex ? 2 : 1);
                u32 value = 0;
                const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), value, hex ? 16 : 10);
                if (!digits.empty() && result.ec == std::errc{} && result.ptr == digits.data() + digits.size() && valid_scalar(static_cast<char32_t>(value)))
                    put_scalar(replacement, static_cast<char32_t>(value));
            } else {
                for (const auto &[name, value] : named)
                    if (entity == name)
                        replacement = value;
            }
            if (replacement.empty()) {
                out += text[i];
            } else {
                out += replacement;
                i = end;
            }
        }
        return make(out);
    }

    UString url_encode(std::string_view text, bool component, bool space_as_plus) {
        std::string out;
        for (const char c : text) {
            const unsigned char u = static_cast<unsigned char>(c);
            const bool unreserved = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.' || u == '_' || u == '~';
            const bool reserved = !component && std::string_view{"/:?#[]@!$&'()*+,;="}.find(c) != std::string_view::npos;
            if (unreserved || reserved)
                out += c;
            else if (c == ' ' && space_as_plus)
                out += '+';
            else
                out += std::format("%{:02X}", static_cast<u32>(u));
        }
        return make(out);
    }

    std::optional<UString> url_decode(std::string_view text, bool plus_as_space) {
        std::string out;
        for (usize i = 0; i < text.size(); ++i) {
            if (text[i] == '%') {
                if (i + 2 >= text.size())
                    return std::nullopt;
                const int high = hex_value(static_cast<char32_t>(static_cast<unsigned char>(text[i + 1])));
                const int low = hex_value(static_cast<char32_t>(static_cast<unsigned char>(text[i + 2])));
                if (high < 0 || low < 0)
                    return std::nullopt;
                out += static_cast<char>(high * 16 + low);
                i += 2;
            } else if (text[i] == '+' && plus_as_space) {
                out += ' ';
            } else {
                out += text[i];
            }
        }
        return UString::try_from_utf8(std::string_view{out});
    }

    UString base64_encode(std::span<const u8> bytes, bool url_safe, bool padded) {
        const char *alphabet = url_safe ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
                                        : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((bytes.size() + 2) / 3 * 4);
        for (usize i = 0; i < bytes.size(); i += 3) {
            const u32 chunk = (static_cast<u32>(bytes[i]) << 16) | (i + 1 < bytes.size() ? static_cast<u32>(bytes[i + 1]) << 8 : 0u) |
                              (i + 2 < bytes.size() ? static_cast<u32>(bytes[i + 2]) : 0u);
            out += alphabet[(chunk >> 18) & 63];
            out += alphabet[(chunk >> 12) & 63];
            if (i + 1 < bytes.size())
                out += alphabet[(chunk >> 6) & 63];
            else if (padded)
                out += '=';
            if (i + 2 < bytes.size())
                out += alphabet[chunk & 63];
            else if (padded)
                out += '=';
        }
        return make(out);
    }

    std::optional<std::vector<u8>> base64_decode(std::string_view text) {
        std::vector<u8> out;
        u32 buffer = 0;
        int bits = 0;
        usize padding = 0;
        usize symbols = 0;
        for (const char c : text) {
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
                continue;
            if (c == '=') {
                ++padding;
                continue;
            }
            if (padding != 0)
                return std::nullopt; // data after padding
            int value = -1;
            if (c >= 'A' && c <= 'Z')
                value = c - 'A';
            else if (c >= 'a' && c <= 'z')
                value = c - 'a' + 26;
            else if (c >= '0' && c <= '9')
                value = c - '0' + 52;
            else if (c == '+' || c == '-')
                value = 62;
            else if (c == '/' || c == '_')
                value = 63;
            else
                return std::nullopt;
            ++symbols;
            buffer = (buffer << 6) | static_cast<u32>(value);
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out.push_back(static_cast<u8>((buffer >> bits) & 0xFF));
            }
        }
        if (symbols % 4 == 1 || padding > 2 || (padding != 0 && (symbols + padding) % 4 != 0))
            return std::nullopt;
        return out;
    }

    UString hex_encode(std::span<const u8> bytes, bool uppercase) {
        std::string out;
        out.reserve(bytes.size() * 2);
        for (const u8 b : bytes)
            out += uppercase ? std::format("{:02X}", b) : std::format("{:02x}", b);
        return make(out);
    }

    std::optional<std::vector<u8>> hex_decode(std::string_view text) {
        if (text.size() % 2 != 0)
            return std::nullopt;
        std::vector<u8> out;
        for (usize i = 0; i < text.size(); i += 2) {
            const int high = hex_value(static_cast<char32_t>(static_cast<unsigned char>(text[i])));
            const int low = hex_value(static_cast<char32_t>(static_cast<unsigned char>(text[i + 1])));
            if (high < 0 || low < 0)
                return std::nullopt;
            out.push_back(static_cast<u8>(high * 16 + low));
        }
        return out;
    }

    // =======================================================================================================================================
    // Case styles

    bool is_letter(char32_t c) noexcept {
        const auto in = [c](char32_t lo, char32_t hi) { return c >= lo && c <= hi; };
        return in(U'a', U'z') || in(U'A', U'Z') || c == 0xAA || c == 0xB5 || c == 0xBA || (in(0xC0, 0x24F) && c != 0xD7 && c != 0xF7) || (in(0x386, 0x3FF) && c != 0x387 && c != 0x3F6) ||
               (in(0x400, 0x52F) && !in(0x482, 0x489)) || in(0x531, 0x556) || in(0x561, 0x587) || in(0x5D0, 0x5EA) || in(0x620, 0x64A) || in(0x671, 0x6D3) ||
               in(0x904, 0x939) || in(0xE01, 0xE30) || in(0x10A0, 0x10FF) || in(0x1100, 0x11FF) || in(0x1E00, 0x1FFF) || in(0x3041, 0x3096) || in(0x30A1, 0x30FA) ||
               in(0x3400, 0x4DBF) || in(0x4E00, 0x9FFF) || in(0xAC00, 0xD7A3) || in(0xFF21, 0xFF3A) || in(0xFF41, 0xFF5A) || in(0x20000, 0x2FA1F);
    }

    namespace {

        [[nodiscard]] bool is_word_char(char32_t c) noexcept {
            if (c < 0x80)
                return is_ascii_alnum(c);
            if (is_whitespace(c))
                return false;
            if (c >= 0x80 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA)
                return false;
            return !((c >= 0x2000 && c <= 0x206F) || (c >= 0x3000 && c <= 0x303F));
        }

        [[nodiscard]] bool is_upper_scalar(char32_t c) noexcept {
            return to_lower(c) != c;
        }
        [[nodiscard]] bool is_lower_scalar(char32_t c) noexcept {
            return to_upper(c) != c;
        }

        [[nodiscard]] std::string capitalize_word(const UString &word, bool rest_lower) {
            std::string out;
            bool first = true;
            for (const char32_t c : to_scalars(word.cpp_string_view())) {
                put_scalar(out, first ? to_upper(c) : (rest_lower ? to_lower(c) : c));
                first = false;
            }
            return out;
        }

    } // namespace

    std::vector<UString> split_words(std::string_view text) {
        const std::u32string scalars = to_scalars(text);
        std::vector<UString> words;
        std::u32string current;
        const auto flush = [&] {
            if (!current.empty())
                words.push_back(make(from_scalars(current)));
            current.clear();
        };
        for (usize i = 0; i < scalars.size(); ++i) {
            const char32_t c = scalars[i];
            if (!is_word_char(c)) {
                flush();
                continue;
            }
            if (!current.empty()) {
                const char32_t previous = current.back();
                const bool lower_to_upper = (is_lower_scalar(previous) || is_ascii_digit(previous)) && is_upper_scalar(c);
                const bool acronym_end = is_upper_scalar(previous) && is_upper_scalar(c) && i + 1 < scalars.size() && is_lower_scalar(scalars[i + 1]);
                if (lower_to_upper || acronym_end)
                    flush();
            }
            current.push_back(c);
        }
        flush();
        return words;
    }

    namespace {
        [[nodiscard]] UString join_words(std::string_view text, std::string_view glue, int word_case /*0 lower 1 upper 2 camel 3 pascal*/) {
            const std::vector<UString> words = split_words(text);
            std::string out;
            for (usize i = 0; i < words.size(); ++i) {
                if (i != 0)
                    out += glue;
                switch (word_case) {
                case 0:
                    out += to_lower(words[i]).cpp_string_view();
                    break;
                case 1:
                    out += to_upper(words[i]).cpp_string_view();
                    break;
                case 2:
                    out += i == 0 ? to_lower(words[i]).cpp_string() : capitalize_word(words[i], true);
                    break;
                default:
                    out += capitalize_word(words[i], true);
                    break;
                }
            }
            return make(out);
        }
    } // namespace

    UString to_snake_case(std::string_view text) {
        return join_words(text, "_", 0);
    }
    UString to_screaming_snake_case(std::string_view text) {
        return join_words(text, "_", 1);
    }
    UString to_kebab_case(std::string_view text) {
        return join_words(text, "-", 0);
    }
    UString to_camel_case(std::string_view text) {
        return join_words(text, "", 2);
    }
    UString to_pascal_case(std::string_view text) {
        return join_words(text, "", 3);
    }

    UString to_title_case(std::string_view text) {
        std::string out;
        bool start = true;
        for (const char32_t c : to_scalars(text)) {
            put_scalar(out, start ? to_upper(c) : to_lower(c));
            start = is_whitespace(c);
        }
        return make(out);
    }

    UString to_sentence_case(std::string_view text) {
        std::string out;
        bool start = true;
        for (const char32_t c : to_scalars(text)) {
            if (start && is_word_char(c)) {
                put_scalar(out, to_upper(c));
                start = false;
            } else {
                put_scalar(out, to_lower(c));
            }
            if (c == U'.' || c == U'!' || c == U'?')
                start = true;
        }
        return make(out);
    }

    UString capitalize(std::string_view text) {
        const std::u32string scalars = to_scalars(text);
        if (scalars.empty())
            return make(text);
        std::string out;
        put_scalar(out, to_upper(scalars[0]));
        for (usize i = 1; i < scalars.size(); ++i)
            put_scalar(out, scalars[i]);
        return make(out);
    }

    UString swap_case(std::string_view text) {
        std::string out;
        for (const char32_t c : to_scalars(text))
            put_scalar(out, is_upper_scalar(c) ? to_lower(c) : to_upper(c));
        return make(out);
    }

    // =======================================================================================================================================
    // Layout

    UString truncate_middle(std::string_view text, usize max_scalars, std::string_view ellipsis) {
        const std::u32string scalars = to_scalars(text);
        if (scalars.size() <= max_scalars)
            return make(text);
        const std::u32string mark = to_scalars(ellipsis);
        if (max_scalars <= mark.size())
            return make(from_scalars(std::u32string_view{mark}.substr(0, max_scalars)));
        const usize keep = max_scalars - mark.size();
        const usize left = (keep + 1) / 2;
        const usize right = keep - left;
        return make(from_scalars(std::u32string_view{scalars}.substr(0, left)) + std::string{ellipsis} +
                    from_scalars(std::u32string_view{scalars}.substr(scalars.size() - right)));
    }

    UString wrap_text(std::string_view text, usize width) {
        if (width == 0)
            return make(text);
        std::string out;
        usize line_start = 0;
        bool first_line = true;
        while (line_start <= text.size()) {
            usize line_end = text.find('\n', line_start);
            const bool last = line_end == std::string_view::npos;
            if (last)
                line_end = text.size();
            if (!first_line)
                out += '\n';
            first_line = false;
            usize column = 0;
            bool line_has_word = false;
            for (const UString &word : split_whitespace(text.substr(line_start, line_end - line_start))) {
                std::u32string scalars = to_scalars(word.cpp_string_view());
                const auto emit = [&](std::u32string_view piece) {
                    if (line_has_word && column + 1 + piece.size() > width) {
                        out += '\n';
                        column = 0;
                        line_has_word = false;
                    }
                    if (line_has_word) {
                        out += ' ';
                        ++column;
                    }
                    out += from_scalars(piece);
                    column += piece.size();
                    line_has_word = true;
                };
                while (scalars.size() > width) {
                    if (line_has_word) {
                        out += '\n';
                        column = 0;
                        line_has_word = false;
                    }
                    emit(std::u32string_view{scalars}.substr(0, width));
                    scalars.erase(0, width);
                }
                if (!scalars.empty())
                    emit(scalars);
            }
            if (last)
                break;
            line_start = line_end + 1;
        }
        return make(out);
    }

    UString indent_text(std::string_view text, std::string_view prefix) {
        std::string out;
        usize start = 0;
        while (start < text.size()) {
            usize end = text.find('\n', start);
            const usize stop = end == std::string_view::npos ? text.size() : end;
            if (stop > start && !(stop - start == 1 && text[start] == '\r'))
                out += prefix;
            out.append(text.substr(start, stop - start));
            if (end == std::string_view::npos)
                break;
            out += '\n';
            start = end + 1;
        }
        return make(out);
    }

    UString dedent_text(std::string_view text) {
        std::vector<std::string_view> lines;
        usize start = 0;
        while (true) {
            const usize end = text.find('\n', start);
            lines.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
            if (end == std::string_view::npos)
                break;
            start = end + 1;
        }
        usize common = std::string_view::npos;
        for (const std::string_view line : lines) {
            const usize indent = line.find_first_not_of(" \t");
            if (indent == std::string_view::npos)
                continue; // blank lines do not count
            common = std::min(common, indent);
        }
        if (common == std::string_view::npos)
            common = 0;
        std::string out;
        for (usize i = 0; i < lines.size(); ++i) {
            if (i != 0)
                out += '\n';
            const std::string_view line = lines[i];
            const usize indent = line.find_first_not_of(" \t");
            out.append(indent == std::string_view::npos ? std::string_view{} : line.substr(std::min(common, line.size())));
        }
        return make(out);
    }

    UString format_table(const std::vector<std::vector<UString>> &rows, std::span<const Align> alignments, TableStyle style) {
        usize columns = 0;
        for (const auto &row : rows)
            columns = std::max(columns, row.size());
        if (columns == 0)
            return {};
        std::vector<usize> widths(columns, style == TableStyle::Markdown ? 3 : 1);
        for (const auto &row : rows)
            for (usize c = 0; c < row.size(); ++c)
                widths[c] = std::max(widths[c], row[c].size());
        const auto align_of = [&](usize c) { return c < alignments.size() ? alignments[c] : Align::Left; };
        const auto cell = [&](const std::vector<UString> &row, usize c) {
            const UString empty;
            const UString &text = c < row.size() ? row[c] : empty;
            const int mode = align_of(c) == Align::Right ? 0 : align_of(c) == Align::Left ? 1 : 2;
            return Detail::pad_impl(text.cpp_string_view(), widths[c], U' ', mode).cpp_string();
        };
        const auto repeat = [](std::string_view piece, usize count) {
            std::string out;
            for (usize i = 0; i < count; ++i)
                out += piece;
            return out;
        };
        std::string out;
        if (style == TableStyle::Box) {
            const auto rule = [&](std::string_view left, std::string_view mid, std::string_view right) {
                std::string line{left};
                for (usize c = 0; c < columns; ++c)
                    line += repeat("\xE2\x94\x80", widths[c] + 2) + std::string{c + 1 == columns ? right : mid};
                return line + "\n";
            };
            out += rule("\xE2\x94\x8C", "\xE2\x94\xAC", "\xE2\x94\x90");
            for (usize r = 0; r < rows.size(); ++r) {
                out += "\xE2\x94\x82";
                for (usize c = 0; c < columns; ++c)
                    out += " " + cell(rows[r], c) + " \xE2\x94\x82";
                out += "\n";
                if (r == 0 && rows.size() > 1)
                    out += rule("\xE2\x94\x9C", "\xE2\x94\xBC", "\xE2\x94\xA4");
            }
            out += rule("\xE2\x94\x94", "\xE2\x94\xB4", "\xE2\x94\x98");
        } else if (style == TableStyle::Markdown) {
            for (usize r = 0; r < rows.size(); ++r) {
                out += "|";
                for (usize c = 0; c < columns; ++c)
                    out += " " + cell(rows[r], c) + " |";
                out += "\n";
                if (r == 0) {
                    out += "|";
                    for (usize c = 0; c < columns; ++c) {
                        std::string dashes = repeat("-", widths[c]);
                        if (align_of(c) == Align::Right)
                            dashes.back() = ':';
                        else if (align_of(c) == Align::Center) {
                            dashes.front() = ':';
                            dashes.back() = ':';
                        }
                        out += " " + dashes + " |";
                    }
                    out += "\n";
                }
            }
        } else {
            for (usize r = 0; r < rows.size(); ++r) {
                std::string line;
                for (usize c = 0; c < columns; ++c)
                    line += (c == 0 ? "" : "  ") + cell(rows[r], c);
                out += trim_end(line).cpp_string() + "\n";
                if (r == 0 && rows.size() > 1) {
                    std::string rule;
                    for (usize c = 0; c < columns; ++c)
                        rule += (c == 0 ? "" : "  ") + repeat("-", widths[c]);
                    out += rule + "\n";
                }
            }
        }
        return make(out);
    }

} // namespace SFT::Foundation
