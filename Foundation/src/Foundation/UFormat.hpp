#pragma once

#include <Foundation/NumericConcepts.hpp>
#include <Foundation/UText.hpp>

#include <chrono>
#include <ctime>
#include <locale>
#include <span>
#include <stdexcept>

// Common formatting on top of `UString`/`ustr` (UText.hpp): numbers with digit grouping in any convention, money in any integer width, percentages,
// scientific/engineering/SI/compact notation, byte sizes, ordinals, roman numerals, English number words, durations, relative times, timestamps,
// lists and plurals, integers in any base with separators, hex dumps, escaping and encodings (C, JSON, HTML, URL, base64, hex), quoting, case styles,
// word wrap, indentation and tables, and the `<iomanip>`/`<ctime>`/`<locale>` facilities (`put_time`, `quoted`, `hexfloat`, locale grouping).
//
// Every function returns a `UString`. `StdText` (end of this file) has the same functions returning `std::string`, for code that has not moved over.
//
// Numbers of every width are formatted exactly, through their decimal digits: `u256` and `i256` group and round like an `int`, and a float is
// formatted from its shortest round-trip text (the digits a `to_ustring` would show), so `2.675` rounds to `2.68`, not to the binary neighbour that
// `printf` rounds from. Where a function takes `f64` for display (SI, bytes, compact), a wide integer is converted first and loses digits past 53 bits.

namespace SFT::Foundation {

    // ---- rounding and number layout ----

    enum class RoundingMode : u8 {
        /// Ties go to the even digit (banker's rounding; `printf`'s tie rule, and the least biased for sums).
        HalfEven,
        /// Ties away from zero (what is taught in school).
        HalfUp,
        /// Ties toward zero.
        HalfDown,
        /// Any remainder rounds away from zero.
        Up,
        /// Truncate toward zero.
        Down,
        /// Toward negative infinity.
        Floor,
        /// Toward positive infinity.
        Ceiling,
    };

    enum class NegativeStyle : u8 {
        /// -1,234.50
        Minus,
        /// (1,234.50), accounting style.
        Parentheses,
        /// 1,234.50-
        Trailing,
    };

    /// How a number is written: separators, grouping, signs, digits. Presets for common conventions are the static functions; change any field.
    struct NumberFormat {
        /// Between groups of integer digits ("," "." " " "’" U+202F ...). Empty = no grouping.
        UString group_separator = ",";
        UString decimal_separator = ".";
        /// Digits in the group nearest the point, and in the groups beyond it (3,3 = 1,234,567; 3,2 = 12,34,567 as in India; 4,4 = 1234,5678 as in East Asia).
        u8 primary_group = 3;
        u8 secondary_group = 3;
        /// Grouping starts only when the integer has at least `primary_group + min_grouping_digits - 1`... see below: 1 groups 1,234; 2 leaves 1234 and groups 12,345 (Spanish, Polish).
        u8 min_grouping_digits = 1;
        UString minus_sign = "-";
        UString plus_sign = "+";
        NegativeStyle negative_style = NegativeStyle::Minus;
        bool show_plus = false;
        /// The scalar that stands for 0; the other digits follow it (U+0660 for Arabic-Indic, U+06F0 Persian, U+0966 Devanagari).
        char32_t zero_digit = U'0';
        /// Fraction digits shown at least (padded with zeros) and at most (rounded); -1 = as many as the value has. For integers only the minimum matters.
        i32 min_fraction_digits = 0;
        i32 max_fraction_digits = 3;
        RoundingMode rounding = RoundingMode::HalfEven;

        [[nodiscard]] static const NumberFormat &en_us();
        [[nodiscard]] static const NumberFormat &en_in();
        [[nodiscard]] static const NumberFormat &de_de();
        [[nodiscard]] static const NumberFormat &de_ch();
        [[nodiscard]] static const NumberFormat &fr_fr();
        [[nodiscard]] static const NumberFormat &es_es();
        [[nodiscard]] static const NumberFormat &ru_ru();
        [[nodiscard]] static const NumberFormat &ar_eg();
        [[nodiscard]] static const NumberFormat &si();
        /// No grouping, '.' decimal point, ASCII minus: the shape programs exchange.
        [[nodiscard]] static const NumberFormat &plain();
        /// By tag ("en-US", "de_DE", "fr", "en-IN", ...). Unknown tags give `en_us()`.
        [[nodiscard]] static const NumberFormat &for_locale(std::string_view tag);

        [[nodiscard]] NumberFormat with_fraction(i32 minimum, i32 maximum) const;
        [[nodiscard]] NumberFormat with_fraction(i32 digits) const {
            return with_fraction(digits, digits);
        }
        [[nodiscard]] NumberFormat with_separators(UString group, UString decimal) const;
        [[nodiscard]] NumberFormat with_rounding(RoundingMode mode) const;
        [[nodiscard]] NumberFormat with_plus(bool show) const;
    };

    namespace Detail {

        /// A finite decimal value as digits and a scale: `digits` (no leading zeros except "0") times 10^-scale. `kind` marks infinity and NaN.
        struct Decimal {
            enum class Kind : u8 { Finite, Infinity, NotANumber };
            bool negative = false;
            std::string digits = "0";
            i32 scale = 0;
            Kind kind = Kind::Finite;
        };

        [[nodiscard]] Decimal decimal_from_text(std::string_view text);
        /// The value rounded to `scale` fraction digits (no change if it has fewer).
        [[nodiscard]] Decimal decimal_rounded(Decimal value, i32 scale, RoundingMode mode);
        [[nodiscard]] UString render_decimal(Decimal value, const NumberFormat &format);

        template <class T>
        concept DisplayNumber = (Integer<T> || Float<T>) && !Boolean<T>;

        template <class T>
        [[nodiscard]] Decimal to_decimal(const T &value) {
            return decimal_from_text(to_ustring(value).cpp_string_view());
        }

        template <class T>
        [[nodiscard]] f64 to_f64(const T &value) {
            return static_cast<f64>(value);
        }

        /// Quotient of `numerator / denominator` rounded by `mode` (any signed storage width). The denominator must not be zero.
        template <class T>
        [[nodiscard]] T divide_rounded(T numerator, T denominator, RoundingMode mode) {
            const T zero{};
            const T one{1};
            T quotient = numerator / denominator;
            const T remainder = numerator % denominator;
            if (remainder == zero)
                return quotient;
            const bool negative = (numerator < zero) != (denominator < zero);
            const T twice = (remainder < zero ? zero - remainder : remainder) * T{2};
            const T divisor_magnitude = denominator < zero ? zero - denominator : denominator;
            bool away = false;
            switch (mode) {
            case RoundingMode::Up:
                away = true;
                break;
            case RoundingMode::Down:
                break;
            case RoundingMode::Floor:
                away = negative;
                break;
            case RoundingMode::Ceiling:
                away = !negative;
                break;
            case RoundingMode::HalfUp:
                away = twice >= divisor_magnitude;
                break;
            case RoundingMode::HalfDown:
                away = twice > divisor_magnitude;
                break;
            case RoundingMode::HalfEven:
                away = twice > divisor_magnitude || (twice == divisor_magnitude && (quotient % T{2}) != zero);
                break;
            }
            if (away)
                quotient = negative ? quotient - one : quotient + one;
            return quotient;
        }

    } // namespace Detail

    // ---- numbers ----

    /// Any integer or float with the format's grouping, separators and digits. `format_number(1234567)` is "1,234,567";
    /// `format_number(1234.5, NumberFormat::de_de())` is "1.234,5".
    template <Detail::DisplayNumber T>
    [[nodiscard]] UString format_number(const T &value, const NumberFormat &format = NumberFormat::en_us()) {
        return Detail::render_decimal(Detail::to_decimal(value), format);
    }
    /// Exactly `fraction_digits` after the point (rounded by the format's mode, padded with zeros).
    template <Detail::DisplayNumber T>
    [[nodiscard]] UString format_fixed(const T &value, i32 fraction_digits, const NumberFormat &format = NumberFormat::en_us()) {
        return Detail::render_decimal(Detail::to_decimal(value), format.with_fraction(fraction_digits));
    }
    /// Digit groups with chosen separators: `format_grouped(1234567.891, U',', U'.')`. `group` of 0 means no separator.
    template <Detail::DisplayNumber T>
    [[nodiscard]] UString format_grouped(const T &value, char32_t group = U',', char32_t decimal = U'.', i32 max_fraction_digits = -1) {
        NumberFormat format = NumberFormat::plain();
        if (group != 0)
            format.group_separator = to_ustring(group);
        format.decimal_separator = to_ustring(decimal);
        format.max_fraction_digits = max_fraction_digits;
        return Detail::render_decimal(Detail::to_decimal(value), format);
    }
    /// A ratio as a percentage: `format_percent(0.256)` is "25.6%", `format_percent(0.5, 2)` is "50.00%".
    template <Detail::DisplayNumber T>
    [[nodiscard]] UString format_percent(const T &ratio, i32 fraction_digits = -1, const NumberFormat &format = NumberFormat::en_us());
    /// `part` of `whole` as a percentage ("37.5%").
    [[nodiscard]] UString format_percent_of(f64 part, f64 whole, i32 fraction_digits = 1, const NumberFormat &format = NumberFormat::en_us());
    /// Per mille ("25‰").
    [[nodiscard]] UString format_permille(f64 ratio, i32 fraction_digits = -1, const NumberFormat &format = NumberFormat::en_us());
    /// 1.2346e+3 style: one digit, the point, `precision` more digits, and the power of ten. `uppercase` writes "E".
    [[nodiscard]] UString format_scientific(f64 value, i32 precision = 6, bool uppercase = false);
    /// Exponent a multiple of three: 12.346e3.
    [[nodiscard]] UString format_engineering(f64 value, i32 precision = 6, bool uppercase = false);
    /// SI prefixes: 1500 -> "1.5 k", with `unit`: 1500 Hz -> "1.5 kHz". Prefixes from quecto (1e-30) to quetta (1e30); `space` puts a space before the prefix.
    [[nodiscard]] UString format_si(f64 value, i32 fraction_digits = 2, std::string_view unit = {}, bool space = true);
    /// Short or long compact notation: 1234567 -> "1.2M" or "1.2 million".
    [[nodiscard]] UString format_compact(f64 value, i32 fraction_digits = 1, bool long_names = false);

    enum class ByteUnits : u8 {
        /// 1024-based, KiB MiB GiB ...
        Iec,
        /// 1000-based, kB MB GB ...
        Si,
        /// 1024-based with the old names, KB MB GB ...
        Jedec,
    };
    /// A byte count as "1.5 MiB". Counts under one kilo show as "512 B". `fraction_digits` is the most shown (trailing zeros dropped).
    [[nodiscard]] UString format_bytes(f64 bytes, ByteUnits units = ByteUnits::Iec, i32 fraction_digits = 1);
    template <Integer T>
    [[nodiscard]] UString format_bytes(const T &bytes, ByteUnits units = ByteUnits::Iec, i32 fraction_digits = 1) {
        return format_bytes(Detail::to_f64(bytes), units, fraction_digits);
    }
    /// Bits per second: "12.5 Mbit/s".
    [[nodiscard]] UString format_bitrate(f64 bits_per_second, i32 fraction_digits = 1);
    /// Hertz: "44.1 kHz".
    [[nodiscard]] UString format_frequency(f64 hertz, i32 fraction_digits = 1);

    /// 1st, 2nd, 3rd, 4th, 11th, 112th, in English.
    template <Integer T>
    [[nodiscard]] UString format_ordinal(const T &value);
    /// "st" "nd" "rd" "th" for the number whose decimal digits are `digits` (no sign).
    [[nodiscard]] std::string_view ordinal_suffix(std::string_view digits) noexcept;
    /// I, IV, MMXXVI. Valid for 1..3999; throws `std::out_of_range` outside it.
    [[nodiscard]] UString format_roman(u32 value, bool lowercase = false);
    [[nodiscard]] std::expected<u32, ParseError> parse_roman(const ustr &text);
    /// "one hundred twenty-three thousand four hundred fifty-six", for integers of any size (to 10^78); negative numbers start "minus".
    template <Integer T>
    [[nodiscard]] UString format_words(const T &value);
    /// "first", "second", "twenty-third", "one hundredth".
    template <Integer T>
    [[nodiscard]] UString format_ordinal_words(const T &value);

    // ---- integers in any base, floats with explicit style ----

    struct IntegerStyle {
        /// 2..36.
        i32 base = 10;
        bool uppercase = false;
        /// "0x", "0b", "0o" before the digits (a prefix is given for bases 2, 8, 16 only).
        bool prefix = false;
        bool show_plus = false;
        /// Zero-pad the digits to at least this many.
        i32 min_digits = 0;
        /// Put `separator` between groups of this many digits (0 = none): 4 and '_' give 0xDEAD_BEEF.
        i32 group_size = 0;
        char32_t separator = U'_';
        /// Total width: pad with `fill` on the left (or the right when `left_align`).
        i32 width = 0;
        char32_t fill = U' ';
        bool left_align = false;
    };
    [[nodiscard]] UString format_integer_digits(std::string_view signed_digits_in_base10, const IntegerStyle &style);
    template <Integer T>
    [[nodiscard]] UString format_integer(const T &value, const IntegerStyle &style = {}) {
        return format_integer_digits(to_ustring(value).cpp_string_view(), style);
    }

    struct FloatStyle {
        std::chars_format format = std::chars_format::general;
        /// Digits after the point (`fixed`, `scientific`), significant digits (`general`); negative = shortest round trip.
        i32 precision = -1;
        bool uppercase = false;
        bool show_plus = false;
        /// Keep the point (and zeros) even with no fraction digits.
        bool show_point = false;
        i32 width = 0;
        char32_t fill = U' ';
        bool left_align = false;
    };
    [[nodiscard]] UString format_float(f64 value, const FloatStyle &style = {});
    /// std::hexfloat: 0x1.8p+1.
    [[nodiscard]] UString format_hex_float(f64 value);

    // ---- money ----

    enum class SymbolPlacement : u8 { Before, After };

    /// An ISO 4217 currency: code, symbol, and how many minor-unit digits it has (2 for dollars, 0 for yen, 3 for dinars).
    struct Currency {
        const char *code;
        const char *symbol;
        u8 minor_digits;
        SymbolPlacement placement;
        /// A space between symbol and amount ("1.234,56 €").
        bool spaced;
        const char *major_name;
        const char *major_plural;
        const char *minor_name;
        const char *minor_plural;

        [[nodiscard]] friend bool operator==(const Currency &a, const Currency &b) noexcept {
            return std::string_view{a.code} == std::string_view{b.code};
        }
        /// 10^minor_digits as a count of minor units in one major unit.
        [[nodiscard]] u64 minor_per_major() const noexcept;
    };

    namespace Currencies {
        inline constexpr Currency USD{"USD", "$", 2, SymbolPlacement::Before, false, "dollar", "dollars", "cent", "cents"};
        inline constexpr Currency EUR{"EUR", "€", 2, SymbolPlacement::Before, false, "euro", "euros", "cent", "cents"};
        inline constexpr Currency GBP{"GBP", "£", 2, SymbolPlacement::Before, false, "pound", "pounds", "penny", "pence"};
        inline constexpr Currency JPY{"JPY", "¥", 0, SymbolPlacement::Before, false, "yen", "yen", "sen", "sen"};
        inline constexpr Currency CNY{"CNY", "¥", 2, SymbolPlacement::Before, false, "yuan", "yuan", "fen", "fen"};
        inline constexpr Currency INR{"INR", "₹", 2, SymbolPlacement::Before, false, "rupee", "rupees", "paisa", "paise"};
        inline constexpr Currency KRW{"KRW", "₩", 0, SymbolPlacement::Before, false, "won", "won", "jeon", "jeon"};
        inline constexpr Currency CHF{"CHF", "CHF", 2, SymbolPlacement::Before, true, "franc", "francs", "centime", "centimes"};
        inline constexpr Currency CAD{"CAD", "$", 2, SymbolPlacement::Before, false, "dollar", "dollars", "cent", "cents"};
        inline constexpr Currency AUD{"AUD", "$", 2, SymbolPlacement::Before, false, "dollar", "dollars", "cent", "cents"};
        inline constexpr Currency NZD{"NZD", "$", 2, SymbolPlacement::Before, false, "dollar", "dollars", "cent", "cents"};
        inline constexpr Currency HKD{"HKD", "$", 2, SymbolPlacement::Before, false, "dollar", "dollars", "cent", "cents"};
        inline constexpr Currency SGD{"SGD", "$", 2, SymbolPlacement::Before, false, "dollar", "dollars", "cent", "cents"};
        inline constexpr Currency MXN{"MXN", "$", 2, SymbolPlacement::Before, false, "peso", "pesos", "centavo", "centavos"};
        inline constexpr Currency BRL{"BRL", "R$", 2, SymbolPlacement::Before, true, "real", "reais", "centavo", "centavos"};
        inline constexpr Currency RUB{"RUB", "₽", 2, SymbolPlacement::After, true, "ruble", "rubles", "kopeck", "kopecks"};
        inline constexpr Currency SEK{"SEK", "kr", 2, SymbolPlacement::After, true, "krona", "kronor", "öre", "öre"};
        inline constexpr Currency NOK{"NOK", "kr", 2, SymbolPlacement::After, true, "krone", "kroner", "øre", "øre"};
        inline constexpr Currency DKK{"DKK", "kr", 2, SymbolPlacement::After, true, "krone", "kroner", "øre", "øre"};
        inline constexpr Currency PLN{"PLN", "zł", 2, SymbolPlacement::After, true, "zloty", "zlotys", "grosz", "groszy"};
        inline constexpr Currency CZK{"CZK", "Kč", 2, SymbolPlacement::After, true, "koruna", "korunas", "haléř", "haléřů"};
        inline constexpr Currency TRY{"TRY", "₺", 2, SymbolPlacement::Before, false, "lira", "liras", "kuruş", "kuruş"};
        inline constexpr Currency ZAR{"ZAR", "R", 2, SymbolPlacement::Before, false, "rand", "rand", "cent", "cents"};
        inline constexpr Currency ILS{"ILS", "₪", 2, SymbolPlacement::Before, false, "shekel", "shekels", "agora", "agorot"};
        inline constexpr Currency AED{"AED", "AED", 2, SymbolPlacement::Before, true, "dirham", "dirhams", "fils", "fils"};
        inline constexpr Currency SAR{"SAR", "SAR", 2, SymbolPlacement::Before, true, "riyal", "riyals", "halala", "halalas"};
        inline constexpr Currency THB{"THB", "฿", 2, SymbolPlacement::Before, false, "baht", "baht", "satang", "satang"};
        inline constexpr Currency KWD{"KWD", "KWD", 3, SymbolPlacement::Before, true, "dinar", "dinars", "fils", "fils"};
        inline constexpr Currency BHD{"BHD", "BHD", 3, SymbolPlacement::Before, true, "dinar", "dinars", "fils", "fils"};
        inline constexpr Currency BTC{"BTC", "₿", 8, SymbolPlacement::Before, false, "bitcoin", "bitcoins", "satoshi", "satoshis"};
        /// Looks a code up case-insensitively ("usd"); `nullptr` if it is not in this table.
        [[nodiscard]] const Currency *find(std::string_view code) noexcept;
    } // namespace Currencies

    enum class MoneyNegative : u8 {
        /// -$1,234.50
        MinusBefore,
        /// $-1,234.50
        MinusAfterSymbol,
        /// ($1,234.50)
        Parentheses,
        /// $1,234.50-
        Trailing,
    };
    enum class MoneyDisplay : u8 {
        /// $, €
        Symbol,
        /// USD, EUR
        Code,
        /// dollars, euros
        Name,
        /// Just the number.
        None,
    };
    struct MoneyFormat {
        NumberFormat number = NumberFormat::en_us();
        MoneyDisplay display = MoneyDisplay::Symbol;
        MoneyNegative negative = MoneyNegative::MinusBefore;
        /// Where to put the symbol; empty = the currency's own placement.
        std::optional<SymbolPlacement> placement;
        /// Drop ".00" on whole amounts.
        bool hide_zero_minor = false;
        bool show_plus = false;
    };

    namespace Detail {
        [[nodiscard]] UString format_money_digits(std::string_view signed_minor_digits, const Currency &currency, const MoneyFormat &format);
        [[nodiscard]] UString money_words_digits(std::string_view signed_minor_digits, const Currency &currency);
        [[nodiscard]] std::expected<std::string, ParseError> parse_money_digits(std::string_view text, const Currency &currency, const NumberFormat &format);
    } // namespace Detail

    /// A whole number of minor units (cents) written as an amount with `decimals` fraction digits: 123456 with 2 -> "1,234.56". Any integer width.
    template <Integer T>
    [[nodiscard]] UString format_minor_units(const T &minor, i32 decimals, const NumberFormat &format = NumberFormat::en_us()) {
        Detail::Decimal value = Detail::decimal_from_text(to_ustring(minor).cpp_string_view());
        value.scale = decimals;
        return Detail::render_decimal(std::move(value), format.with_fraction(decimals));
    }

    template <class T>
    concept MoneyStorage = (std::signed_integral<T> && !std::same_as<T, bool> && !std::same_as<T, char> && sizeof(T) <= 8) || std::same_as<T, i128> ||
                           std::same_as<T, i256>;

    /// An amount of money held as a whole number of minor units (cents, pence, satoshi) in a signed integer of any width -- `i32` for pocket money,
    /// `i64` for most accounting, `i128`/`i256` where totals or currencies with many decimals would overflow. Exact: no floating point anywhere.
    /// Adding, subtracting and multiplying check for overflow and throw `std::overflow_error`; mixing currencies throws `std::invalid_argument`.
    template <MoneyStorage T>
    class Money {
      public:
        using storage_type = T;

        /// Zero in `currency`.
        constexpr explicit Money(const Currency &currency) noexcept
            : currency_(&currency) {
        }
        constexpr Money(const Currency &currency, T minor_units) noexcept
            : minor_(minor_units), currency_(&currency) {
        }

        [[nodiscard]] static Money from_minor(const Currency &currency, T minor_units) noexcept {
            return Money{currency, minor_units};
        }
        /// `whole` major units and `fraction` minor units (sign follows `whole`, or the fraction when `whole` is zero): from_major(USD, 12, 34) = $12.34.
        [[nodiscard]] static Money from_major(const Currency &currency, T whole, T fraction = T{}) {
            const T per = T{static_cast<T>(currency.minor_per_major())};
            if (fraction < T{} || fraction >= per)
                throw std::out_of_range{"Money::from_major: the fraction is not in 0..minor units per major unit"};
            const bool negative = whole < T{};
            const T scaled = checked_mul(whole, per);
            return Money{currency, negative ? checked_sub(scaled, fraction) : checked_add(scaled, fraction)};
        }

        [[nodiscard]] const Currency &currency() const noexcept {
            return *currency_;
        }
        [[nodiscard]] T minor_units() const noexcept {
            return minor_;
        }
        /// Whole major units, truncated toward zero, and the remaining minor units (always >= 0).
        [[nodiscard]] T whole() const {
            return minor_ / T{static_cast<T>(currency_->minor_per_major())};
        }
        [[nodiscard]] T fraction() const {
            const T rest = minor_ % T{static_cast<T>(currency_->minor_per_major())};
            return rest < T{} ? T{} - rest : rest;
        }
        [[nodiscard]] bool is_zero() const noexcept {
            return minor_ == T{};
        }
        [[nodiscard]] bool is_negative() const noexcept {
            return minor_ < T{};
        }
        [[nodiscard]] bool is_positive() const noexcept {
            return minor_ > T{};
        }
        [[nodiscard]] Money abs() const {
            return is_negative() ? -*this : *this;
        }

        [[nodiscard]] Money operator-() const {
            return Money{*currency_, checked_sub(T{}, minor_)};
        }
        friend Money operator+(const Money &a, const Money &b) {
            same_currency(a, b);
            return Money{*a.currency_, checked_add(a.minor_, b.minor_)};
        }
        friend Money operator-(const Money &a, const Money &b) {
            same_currency(a, b);
            return Money{*a.currency_, checked_sub(a.minor_, b.minor_)};
        }
        friend Money operator*(const Money &a, T factor) {
            return Money{*a.currency_, checked_mul(a.minor_, factor)};
        }
        friend Money operator*(T factor, const Money &a) {
            return a * factor;
        }
        Money &operator+=(const Money &other) {
            return *this = *this + other;
        }
        Money &operator-=(const Money &other) {
            return *this = *this - other;
        }
        Money &operator*=(T factor) {
            return *this = *this * factor;
        }
        [[nodiscard]] friend bool operator==(const Money &a, const Money &b) noexcept {
            return *a.currency_ == *b.currency_ && a.minor_ == b.minor_;
        }
        [[nodiscard]] friend std::partial_ordering operator<=>(const Money &a, const Money &b) noexcept {
            if (!(*a.currency_ == *b.currency_))
                return std::partial_ordering::unordered;
            return a.minor_ < b.minor_ ? std::partial_ordering::less : a.minor_ > b.minor_ ? std::partial_ordering::greater : std::partial_ordering::equivalent;
        }

        /// `numerator / denominator` of this amount, rounded to a whole minor unit: `price.scaled(15, 100)` is 15% of it.
        [[nodiscard]] Money scaled(T numerator, T denominator, RoundingMode mode = RoundingMode::HalfEven) const {
            if (denominator == T{})
                throw std::invalid_argument{"Money::scaled: the denominator is zero"};
            return Money{*currency_, Detail::divide_rounded(checked_mul(minor_, numerator), denominator, mode)};
        }
        /// `basis_points` hundredths of a percent of the amount (250 = 2.5%).
        [[nodiscard]] Money basis_points(T basis_points, RoundingMode mode = RoundingMode::HalfEven) const {
            return scaled(basis_points, T{10000}, mode);
        }
        /// Divided into `parts` shares that add up to exactly this amount, the leftover minor units going one each to the first shares.
        [[nodiscard]] std::vector<Money> split(usize parts) const {
            if (parts == 0)
                throw std::invalid_argument{"Money::split: zero parts"};
            const std::vector<T> ratios(parts, T{1});
            return allocate(std::span<const T>{ratios});
        }
        /// Divided in proportion to `ratios` (non-negative, not all zero) with the leftover minor units handed out by largest remainder, so the
        /// shares add up to exactly this amount: `price.allocate({70, 30})`.
        [[nodiscard]] std::vector<Money> allocate(std::span<const T> ratios) const {
            if (ratios.empty())
                throw std::invalid_argument{"Money::allocate: no ratios"};
            T total{};
            for (const T &ratio : ratios) {
                if (ratio < T{})
                    throw std::invalid_argument{"Money::allocate: a ratio is negative"};
                total = checked_add(total, ratio);
            }
            if (total == T{})
                throw std::invalid_argument{"Money::allocate: the ratios are all zero"};
            std::vector<T> shares;
            std::vector<T> remainders;
            T given{};
            for (const T &ratio : ratios) {
                const T product = checked_mul(minor_, ratio);
                shares.push_back(product / total);
                remainders.push_back(product % total);
                given = checked_add(given, shares.back());
            }
            T left = checked_sub(minor_, given); // whole minor units still to hand out (sign follows the amount)
            const T step = left < T{} ? T{-1} : T{1};
            std::vector<usize> order(ratios.size());
            for (usize i = 0; i < order.size(); ++i)
                order[i] = i;
            std::ranges::stable_sort(order, [&](usize a, usize b) {
                const T ra = remainders[a] < T{} ? T{} - remainders[a] : remainders[a];
                const T rb = remainders[b] < T{} ? T{} - remainders[b] : remainders[b];
                return ra > rb;
            });
            for (usize i = 0; left != T{}; i = (i + 1) % order.size()) {
                shares[order[i]] = checked_add(shares[order[i]], step);
                left = checked_sub(left, step);
            }
            std::vector<Money> result;
            result.reserve(shares.size());
            for (const T &share : shares)
                result.push_back(Money{*currency_, share});
            return result;
        }
        /// This amount in another currency at `rate_numerator / rate_denominator` target major units per source major unit... applied to minor units,
        /// adjusted for the two currencies' decimal places, rounded by `mode`.
        [[nodiscard]] Money converted(const Currency &target, T rate_numerator, T rate_denominator, RoundingMode mode = RoundingMode::HalfEven) const {
            if (rate_denominator == T{})
                throw std::invalid_argument{"Money::converted: the rate's denominator is zero"};
            T numerator = checked_mul(minor_, rate_numerator);
            T denominator = rate_denominator;
            for (u8 i = currency_->minor_digits; i < target.minor_digits; ++i)
                numerator = checked_mul(numerator, T{10});
            for (u8 i = target.minor_digits; i < currency_->minor_digits; ++i)
                denominator = checked_mul(denominator, T{10});
            return Money{target, Detail::divide_rounded(numerator, denominator, mode)};
        }
        /// The same amount in a storage type of another width; throws `std::overflow_error` if it does not fit.
        template <MoneyStorage U>
        [[nodiscard]] Money<U> cast() const {
            const U converted = static_cast<U>(minor_);
            if (static_cast<T>(converted) != minor_ || ((converted < U{}) != (minor_ < T{})))
                throw std::overflow_error{"Money::cast: the amount does not fit the new storage type"};
            return Money<U>{*currency_, converted};
        }

        /// "$1,234.56" (see `MoneyFormat`).
        [[nodiscard]] UString format(const MoneyFormat &money_format = {}) const {
            return Detail::format_money_digits(to_ustring(minor_).cpp_string_view(), *currency_, money_format);
        }
        /// "one thousand two hundred thirty-four dollars and fifty-six cents".
        [[nodiscard]] UString in_words() const {
            return Detail::money_words_digits(to_ustring(minor_).cpp_string_view(), *currency_);
        }
        /// Reads "$1,234.56", "1.234,56 EUR", "(12.00)", "-5" ... in `format`'s conventions; the symbol or code is optional but must be `currency`'s.
        template <UText S>
        [[nodiscard]] static std::expected<Money, ParseError> parse(const S &text, const Currency &currency, const NumberFormat &number = NumberFormat::en_us()) {
            auto digits = Detail::parse_money_digits(Detail::text_view(text), currency, number);
            if (!digits)
                return std::unexpected{digits.error()};
            auto value = parse_number<T>(UString{std::string_view{*digits}});
            if (!value)
                return std::unexpected{value.error()};
            return Money{currency, *value};
        }

      private:
        static void same_currency(const Money &a, const Money &b) {
            if (!(*a.currency_ == *b.currency_))
                throw std::invalid_argument{"Money: the two amounts are in different currencies"};
        }
        static T checked_add(T a, T b) {
            if ((b > T{} && a > std::numeric_limits<T>::max() - b) || (b < T{} && a < std::numeric_limits<T>::lowest() - b))
                throw std::overflow_error{"Money: the sum overflows its storage type"};
            return a + b;
        }
        static T checked_sub(T a, T b) {
            if ((b < T{} && a > std::numeric_limits<T>::max() + b) || (b > T{} && a < std::numeric_limits<T>::lowest() + b))
                throw std::overflow_error{"Money: the difference overflows its storage type"};
            return a - b;
        }
        static T checked_mul(T a, T b) {
            if (a == T{} || b == T{})
                return T{};
            const T product = a * b;
            if (product / b != a || (a == T{-1} && b == std::numeric_limits<T>::lowest()) || (b == T{-1} && a == std::numeric_limits<T>::lowest()))
                throw std::overflow_error{"Money: the product overflows its storage type"};
            return product;
        }

        T minor_{};
        const Currency *currency_ = &Currencies::USD;
    };

    using Money32 = Money<i32>;
    using Money64 = Money<i64>;
    using Money128 = Money<i128>;
    using Money256 = Money<i256>;

    /// Money in a currency's notation straight from minor units of any width: `format_money(123456, Currencies::USD)` is "$1,234.56".
    template <Integer T>
    [[nodiscard]] UString format_money(const T &minor_units, const Currency &currency, const MoneyFormat &format = {}) {
        return Detail::format_money_digits(to_ustring(minor_units).cpp_string_view(), currency, format);
    }

    // ---- time ----

    enum class DurationStyle : u8 {
        /// 1d 2h 3m 4s
        Compact,
        /// 1 day, 2 hours, 3 minutes and 4 seconds
        Long,
        /// 26:03:04 (days folded into hours)
        Clock,
        /// P1DT2H3M4S
        Iso8601,
    };
    /// A length of time. `fraction_digits` of seconds are kept (0 rounds to whole seconds, except that anything under a second shows as ms/µs/ns in
    /// Compact and Long). `max_units` limits how many of the largest units show (0 = all that are non-zero).
    [[nodiscard]] UString format_duration(f64 seconds, DurationStyle style = DurationStyle::Compact, i32 fraction_digits = 0, i32 max_units = 0);
    template <class Rep, class Period>
    [[nodiscard]] UString format_duration(std::chrono::duration<Rep, Period> duration, DurationStyle style = DurationStyle::Compact, i32 fraction_digits = 0,
                                          i32 max_units = 0) {
        return format_duration(std::chrono::duration<f64>{duration}.count(), style, fraction_digits, max_units);
    }
    /// "5 minutes ago", "in 2 hours", "just now" (under 5 seconds), "yesterday"/"tomorrow" at one day. Positive `seconds_from_now` is the future.
    [[nodiscard]] UString format_relative_time(f64 seconds_from_now);

    enum class TimestampStyle : u8 {
        /// 2026-12-30T16:20:00Z
        Iso8601,
        /// Wed, 30 Dec 2026 16:20:00 GMT
        Http,
        /// 2026-12-30
        Date,
        /// 16:20:00
        Time,
        /// 2026-12-30 16:20:00
        DateTime,
        /// 20261230T162000Z
        Compact,
        /// 2026-12-30_16-20-00, safe in file names.
        FileName,
        /// December 30, 2026
        LongDate,
    };
    template <class Duration>
    [[nodiscard]] UString format_timestamp(std::chrono::sys_time<Duration> time, TimestampStyle style = TimestampStyle::Iso8601) {
        const auto t = std::chrono::floor<std::chrono::seconds>(time);
        switch (style) {
        case TimestampStyle::Iso8601:
            return uformat("{:%FT%TZ}", t);
        case TimestampStyle::Http:
            return uformat("{:%a, %d %b %Y %T} GMT", t);
        case TimestampStyle::Date:
            return uformat("{:%F}", t);
        case TimestampStyle::Time:
            return uformat("{:%T}", t);
        case TimestampStyle::DateTime:
            return uformat("{:%F %T}", t);
        case TimestampStyle::Compact:
            return uformat("{:%Y%m%dT%H%M%SZ}", t);
        case TimestampStyle::FileName:
            return uformat("{:%Y-%m-%d_%H-%M-%S}", t);
        case TimestampStyle::LongDate:
            return uformat("{:%B %e, %Y}", t);
        }
        return {};
    }
    /// `std::put_time`: a `struct tm` through strftime `pattern` (the current C locale decides names). Empty if the result would not fit 4 KiB.
    template <UText S>
    [[nodiscard]] UString format_time(const std::tm &time, const S &pattern) {
        const std::string pattern_bytes{Detail::text_view(pattern)};
        std::string buffer(4096, '\0');
        const usize written = std::strftime(buffer.data(), buffer.size(), pattern_bytes.c_str(), &time);
        buffer.resize(written);
        return Detail::finish_text(std::move(buffer));
    }
    /// `std::get_time`: reads `text` by strftime `pattern`; `nullopt` if it does not match.
    [[nodiscard]] std::optional<std::tm> parse_time(std::string_view text, std::string_view pattern);

    // ---- words and lists ----

    /// "one", "two" and "three" / "a, b, and c" / "a or b".
    enum class ListStyle : u8 { And, Or, Plain };
    /// Joins `items` as an English list: "a", "a and b", "a, b, and c" (`oxford` = the comma before the last item).
    template <std::ranges::input_range R>
        requires UText<std::ranges::range_value_t<R>>
    [[nodiscard]] UString format_list(R &&items, ListStyle style = ListStyle::And, bool oxford = true) {
        std::vector<std::string> parts;
        for (auto &&item : items)
            parts.emplace_back(Detail::text_view(item));
        const std::string_view word = style == ListStyle::Or ? "or" : "and";
        std::string out;
        for (usize i = 0; i < parts.size(); ++i) {
            if (i != 0) {
                const bool last = i + 1 == parts.size();
                if (style == ListStyle::Plain)
                    out += ", ";
                else if (last)
                    out += (parts.size() > 2 && oxford) ? std::string{", "} + std::string{word} + " " : std::string{" "} + std::string{word} + " ";
                else
                    out += ", ";
            }
            out += parts[i];
        }
        return Detail::finish_text(std::move(out));
    }
    /// `singular` for 1 (or -1), else `plural`; an empty `plural` makes it by English rules (box -> boxes, city -> cities, leaf -> leaves is NOT
    /// handled: give `plural` for irregular words).
    [[nodiscard]] UString pluralize(u64 count, std::string_view singular, std::string_view plural = {});
    /// "1 item", "1,234 items": the count (grouped) and the word, agreeing.
    [[nodiscard]] UString format_count(u64 count, std::string_view singular, std::string_view plural = {}, const NumberFormat &format = NumberFormat::en_us());
    enum class BoolStyle : u8 { TrueFalse, YesNo, OnOff, OneZero, CheckCross, Enabled };
    [[nodiscard]] UString format_bool(bool value, BoolStyle style = BoolStyle::TrueFalse, bool capitalized = false);

    // ---- identifiers and dumps ----

    [[nodiscard]] UString format_pointer(const void *pointer);
    [[nodiscard]] UString format_ipv4(u32 address);
    [[nodiscard]] UString format_mac(std::span<const u8, 6> bytes, char32_t separator = U':', bool uppercase = false);
    [[nodiscard]] UString format_uuid(std::span<const u8, 16> bytes, bool uppercase = false);
    /// Offset, hex bytes and ASCII, 16 per line, like `hexdump -C`.
    [[nodiscard]] UString hexdump(std::span<const u8> bytes, usize bytes_per_line = 16);

    // ---- escaping, quoting, encodings ----

    /// `std::quoted`: wrapped in `delimiter`, with `delimiter` and `escape` inside escaped by `escape`.
    template <UText S>
    [[nodiscard]] UString quoted(const S &text, char32_t delimiter = U'"', char32_t escape = U'\\') {
        const UString d = to_ustring(delimiter);
        const UString e = to_ustring(escape);
        std::string out{d.cpp_string_view()};
        const std::string_view bytes = Detail::text_view(text);
        for (usize at = 0; at < bytes.size();) {
            const usize length = bytes[at] < 0x80 ? 1 : static_cast<unsigned char>(bytes[at]) < 0xE0 ? 2 : static_cast<unsigned char>(bytes[at]) < 0xF0 ? 3 : 4;
            const std::string_view scalar = bytes.substr(at, length);
            if (scalar == d.cpp_string_view() || scalar == e.cpp_string_view())
                out += e.cpp_string_view();
            out += scalar;
            at += length;
        }
        out += d.cpp_string_view();
        return Detail::finish_text(std::move(out));
    }
    /// Reverses `quoted`; `nullopt` if `text` is not one quoted string.
    [[nodiscard]] std::optional<UString> unquoted(std::string_view text, char32_t delimiter = U'"', char32_t escape = U'\\');
    /// C/C++ escapes: \n \t \\ \" \xHH for controls; with `ascii_only`, non-ASCII becomes \uXXXX / \UXXXXXXXX.
    [[nodiscard]] UString escape_c(std::string_view text, bool ascii_only = false);
    [[nodiscard]] std::optional<UString> unescape_c(std::string_view text);
    /// JSON string contents (no surrounding quotes added by `escape_json`; `json_quote` adds them).
    [[nodiscard]] UString escape_json(std::string_view text);
    [[nodiscard]] UString json_quote(std::string_view text);
    [[nodiscard]] std::optional<UString> unescape_json(std::string_view text);
    [[nodiscard]] UString escape_html(std::string_view text);
    [[nodiscard]] UString unescape_html(std::string_view text);
    /// Percent-encoding. `component` keeps only unreserved characters (for query values); otherwise path/URL punctuation stays. `space_as_plus` is for forms.
    [[nodiscard]] UString url_encode(std::string_view text, bool component = true, bool space_as_plus = false);
    [[nodiscard]] std::optional<UString> url_decode(std::string_view text, bool plus_as_space = false);
    [[nodiscard]] UString base64_encode(std::span<const u8> bytes, bool url_safe = false, bool padded = true);
    [[nodiscard]] std::optional<std::vector<u8>> base64_decode(std::string_view text);
    [[nodiscard]] UString hex_encode(std::span<const u8> bytes, bool uppercase = false);
    [[nodiscard]] std::optional<std::vector<u8>> hex_decode(std::string_view text);
    template <UText S>
    [[nodiscard]] UString base64_encode_text(const S &text, bool url_safe = false) {
        const std::string_view bytes = Detail::text_view(text);
        return base64_encode(std::span<const u8>{reinterpret_cast<const u8 *>(bytes.data()), bytes.size()}, url_safe);
    }

    // ---- case styles ----

    /// "hello world" -> "Hello World"
    [[nodiscard]] UString to_title_case(std::string_view text);
    /// "hELLO wORLD" -> "Hello world"
    [[nodiscard]] UString to_sentence_case(std::string_view text);
    [[nodiscard]] UString capitalize(std::string_view text);
    [[nodiscard]] UString swap_case(std::string_view text);
    /// Words split at spaces, punctuation and case changes ("HTTPServer2Go" -> http, server2, go).
    [[nodiscard]] UString to_snake_case(std::string_view text);
    [[nodiscard]] UString to_screaming_snake_case(std::string_view text);
    [[nodiscard]] UString to_kebab_case(std::string_view text);
    [[nodiscard]] UString to_camel_case(std::string_view text);
    [[nodiscard]] UString to_pascal_case(std::string_view text);
    [[nodiscard]] std::vector<UString> split_words(std::string_view text);
    /// A letter in a script with case or a CJK/Kana/Hangul letter (approximate, by block).
    [[nodiscard]] bool is_letter(char32_t c) noexcept;

    // ---- layout ----

    /// Pads to `width` scalars: left aligned, right aligned or centered (`pad_end`, `pad_start`, `pad_center` under the names `<iomanip>` users look for).
    template <UText S>
    [[nodiscard]] UString align_left(const S &text, usize width, char32_t fill = U' ') {
        return pad_end(text, width, fill);
    }
    template <UText S>
    [[nodiscard]] UString align_right(const S &text, usize width, char32_t fill = U' ') {
        return pad_start(text, width, fill);
    }
    template <UText S>
    [[nodiscard]] UString align_center(const S &text, usize width, char32_t fill = U' ') {
        return pad_center(text, width, fill);
    }
    /// Keeps the start and end and puts `ellipsis` in the middle ("/usr/…/file.txt").
    [[nodiscard]] UString truncate_middle(std::string_view text, usize max_scalars, std::string_view ellipsis = "\xE2\x80\xA6");
    /// Greedy word wrap to `width` scalars per line; words longer than a line are split. Existing line breaks are kept.
    [[nodiscard]] UString wrap_text(std::string_view text, usize width);
    /// `prefix` at the start of every non-empty line.
    [[nodiscard]] UString indent_text(std::string_view text, std::string_view prefix = "    ");
    /// Removes the indentation all non-blank lines share.
    [[nodiscard]] UString dedent_text(std::string_view text);

    enum class Align : u8 { Left, Right, Center };
    enum class TableStyle : u8 {
        /// Columns separated by two spaces, header underlined with dashes.
        Plain,
        /// | a | b | with a |---| separator row (GitHub markdown).
        Markdown,
        /// Box drawing characters.
        Box,
    };
    /// Rows of cells (the first is the header) laid out in aligned columns, widths counted in scalars. `alignments` may be shorter than the columns (the rest Left).
    [[nodiscard]] UString format_table(const std::vector<std::vector<UString>> &rows, std::span<const Align> alignments = {}, TableStyle style = TableStyle::Plain);

    // ---- the standard library's locale ----

    /// `std::format` with `{:L}` taking its separators from `locale`.
    template <class... Args>
    [[nodiscard]] UString uformat_locale(const std::locale &locale, std::format_string<Args...> format, Args &&...args) {
        return Detail::finish_text(std::format(locale, format, std::forward<Args>(args)...));
    }
    /// `std::format_to_n`: the formatted text cut to at most `max_scalars` scalars.
    template <class... Args>
    [[nodiscard]] UString uformat_truncated(usize max_scalars, std::format_string<Args...> format, Args &&...args) {
        const UString whole = uformat(format, std::forward<Args>(args)...);
        return truncate(whole, max_scalars, "");
    }

    template <Detail::DisplayNumber T>
    UString format_percent(const T &ratio, i32 fraction_digits, const NumberFormat &format) {
        Detail::Decimal value = Detail::to_decimal(ratio);
        if (value.kind == Detail::Decimal::Kind::Finite)
            value.scale -= 2; // x100
        NumberFormat shaped = fraction_digits >= 0 ? format.with_fraction(fraction_digits) : format;
        return Detail::render_decimal(std::move(value), shaped) + "%";
    }

    template <Integer T>
    UString format_ordinal(const T &value) {
        const UString number = to_ustring(value);
        std::string_view digits = number.cpp_string_view();
        const std::string_view unsigned_digits = digits.starts_with('-') ? digits.substr(1) : digits;
        return number + ordinal_suffix(unsigned_digits);
    }

    namespace Detail {
        [[nodiscard]] UString words_from_digits(std::string_view signed_digits, bool ordinal);
    }
    template <Integer T>
    UString format_words(const T &value) {
        return Detail::words_from_digits(to_ustring(value).cpp_string_view(), false);
    }
    template <Integer T>
    UString format_ordinal_words(const T &value) {
        return Detail::words_from_digits(to_ustring(value).cpp_string_view(), true);
    }

    // ---- the same, returning std::string ----

    /// Every function above, returning `std::string` (UTF-8). `StdText::format_grouped(1234567)` is "1,234,567".
    namespace StdText {
#define SFT_STD_TWIN(name)                                                                                                                                     \
    template <class... Args>                                                                                                                                   \
    [[nodiscard]] std::string name(Args &&...args) {                                                                                                           \
        return ::SFT::Foundation::name(std::forward<Args>(args)...).cpp_string();                                                                              \
    }
        SFT_STD_TWIN(format_number)
        SFT_STD_TWIN(format_fixed)
        SFT_STD_TWIN(format_grouped)
        SFT_STD_TWIN(format_percent)
        SFT_STD_TWIN(format_percent_of)
        SFT_STD_TWIN(format_permille)
        SFT_STD_TWIN(format_scientific)
        SFT_STD_TWIN(format_engineering)
        SFT_STD_TWIN(format_si)
        SFT_STD_TWIN(format_compact)
        SFT_STD_TWIN(format_bytes)
        SFT_STD_TWIN(format_bitrate)
        SFT_STD_TWIN(format_frequency)
        SFT_STD_TWIN(format_ordinal)
        SFT_STD_TWIN(format_roman)
        SFT_STD_TWIN(format_words)
        SFT_STD_TWIN(format_ordinal_words)
        SFT_STD_TWIN(format_integer)
        SFT_STD_TWIN(format_float)
        SFT_STD_TWIN(format_hex_float)
        SFT_STD_TWIN(format_minor_units)
        SFT_STD_TWIN(format_money)
        SFT_STD_TWIN(format_duration)
        SFT_STD_TWIN(format_relative_time)
        SFT_STD_TWIN(format_timestamp)
        SFT_STD_TWIN(format_time)
        SFT_STD_TWIN(format_list)
        SFT_STD_TWIN(pluralize)
        SFT_STD_TWIN(format_count)
        SFT_STD_TWIN(format_bool)
        SFT_STD_TWIN(format_pointer)
        SFT_STD_TWIN(format_ipv4)
        SFT_STD_TWIN(format_mac)
        SFT_STD_TWIN(format_uuid)
        SFT_STD_TWIN(hexdump)
        SFT_STD_TWIN(quoted)
        SFT_STD_TWIN(escape_c)
        SFT_STD_TWIN(escape_json)
        SFT_STD_TWIN(json_quote)
        SFT_STD_TWIN(escape_html)
        SFT_STD_TWIN(unescape_html)
        SFT_STD_TWIN(url_encode)
        SFT_STD_TWIN(base64_encode)
        SFT_STD_TWIN(hex_encode)
        SFT_STD_TWIN(to_title_case)
        SFT_STD_TWIN(to_sentence_case)
        SFT_STD_TWIN(capitalize)
        SFT_STD_TWIN(swap_case)
        SFT_STD_TWIN(to_snake_case)
        SFT_STD_TWIN(to_screaming_snake_case)
        SFT_STD_TWIN(to_kebab_case)
        SFT_STD_TWIN(to_camel_case)
        SFT_STD_TWIN(to_pascal_case)
        SFT_STD_TWIN(truncate_middle)
        SFT_STD_TWIN(wrap_text)
        SFT_STD_TWIN(indent_text)
        SFT_STD_TWIN(dedent_text)
        SFT_STD_TWIN(format_table)
        SFT_STD_TWIN(align_left)
        SFT_STD_TWIN(align_right)
        SFT_STD_TWIN(align_center)
        SFT_STD_TWIN(uformat_locale)
#undef SFT_STD_TWIN
    } // namespace StdText

} // namespace SFT::Foundation
