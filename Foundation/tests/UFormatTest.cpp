// UFormat.hpp: number layout in every convention and width, money in any integer width, notations, time, lists, escapes, encodings, case styles,
// layout, and the std::string twins.

#include <Foundation/Foundation.hpp>

#include <cstdlib>
#include <map>

namespace {
    int g_failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            SFT::Foundation::log_error("FAILED: {}", message);
            ++g_failures;
        }
    }
    template <class A, class B>
    void check_eq(const A &actual, const B &expected, const char *message) {
        if (!(actual == expected)) {
            SFT::Foundation::log_error("FAILED: {} (got \"{}\")", message, actual);
            ++g_failures;
        }
    }
} // namespace

int main() {
    using namespace SFT::Foundation;
    using namespace SFT::Foundation::Literals;

    // ---- number layout ----
    check_eq(format_number(1234567), "1,234,567", "commas");
    check_eq(format_number(-1234567), "-1,234,567", "negative");
    check_eq(format_number(1234.5), "1,234.5", "float");
    check_eq(format_number(1234.5, NumberFormat::de_de()), "1.234,5", "German");
    check_eq(format_number(1234567.891, NumberFormat::fr_fr()), "1\u202F234\u202F567,891", "French narrow no-break space");
    check_eq(format_number(1234567, NumberFormat::en_in()), "12,34,567", "Indian grouping");
    check_eq(format_number(1234, NumberFormat::es_es()), "1234", "Spanish leaves four digits");
    check_eq(format_number(12345, NumberFormat::es_es()), "12.345", "Spanish groups five");
    check_eq(format_number(1234567, NumberFormat::de_ch()), "1\u2019234\u2019567", "Swiss");
    check_eq(format_number(1234, NumberFormat::ar_eg()), "\u0661\u066C\u0662\u0663\u0664", "Arabic-Indic digits");
    check_eq(format_fixed(1234.5, 2), "1,234.50", "fixed pads");
    check_eq(format_fixed(2.675, 2), "2.68", "rounds the shortest decimal (half even: 2.675 -> 2.68)");
    check_eq(format_fixed(2.665, 2), "2.66", "half even goes to the even digit");
    check_eq(format_fixed(2.5, 0, NumberFormat::en_us().with_rounding(RoundingMode::HalfUp)), "3", "half up");
    check_eq(format_fixed(-2.5, 0, NumberFormat::en_us().with_rounding(RoundingMode::HalfEven)), "-2", "negative half even");
    check_eq(format_fixed(-2.1, 0, NumberFormat::en_us().with_rounding(RoundingMode::Floor)), "-3", "floor");
    check_eq(format_fixed(2.1, 0, NumberFormat::en_us().with_rounding(RoundingMode::Ceiling)), "3", "ceiling");
    check_eq(format_fixed(-0.001, 2), "0.00", "no negative zero");
    check_eq(format_number(-5, NumberFormat::en_us().with_plus(true)), "-5", "plus never on negatives");
    check_eq(format_number(5, NumberFormat::en_us().with_plus(true)), "+5", "plus");
    NumberFormat accounting = NumberFormat::en_us();
    accounting.negative_style = NegativeStyle::Parentheses;
    check_eq(format_number(-1234), "-1,234", "default minus");
    check_eq(format_number(-1234, accounting), "(1,234)", "parentheses");
    check_eq(format_grouped(1234567.891, U'_', U'.'), "1_234_567.891", "chosen separators");
    check_eq(format_grouped(1234567, U'\0'), "1234567", "no separator");
    check_eq(format_number(u128{1} << 100), "1,267,650,600,228,229,401,496,703,205,376", "u128 grouped");
    check_eq(format_number(-(i256{1} << 200)), "-1,606,938,044,258,990,275,541,962,092,341,162,602,522,202,993,782,792,835,301,376", "i256 grouped");
    check_eq(format_number(1.5_f16), "1.5", "f16");
    check_eq(format_number(1e20), "100,000,000,000,000,000,000", "float with a large exponent");
    check_eq(format_number(1.5e-7, NumberFormat::en_us().with_fraction(0, 9)), "0.00000015", "small float");
    check_eq(format_number(std::numeric_limits<f64>::infinity()), "\u221E", "infinity");
    check_eq(format_percent(0.256), "25.6%", "percent");
    check_eq(format_percent(0.5, 2), "50.00%", "percent digits");
    check_eq(format_percent_of(3, 8), "37.5%", "percent of");
    check_eq(format_permille(0.025), "25\u2030", "per mille");
    check_eq(format_scientific(1234.5, 3), "1.234e+03", "scientific");
    check_eq(format_engineering(12345.0, 2), "12.35e+03", "engineering");
    check_eq(format_engineering(0.00012, 1), "120.0e-06", "engineering negative exponent");
    check_eq(format_si(1500.0, 2, "Hz"), "1.5 kHz", "SI");
    check_eq(format_si(0.0000025, 2, "s"), "2.5 \u00B5s", "SI micro");
    check_eq(format_si(999999.0, 1, "B"), "1 MB", "SI carries");
    check_eq(format_si(7.0, 2, "A"), "7 A", "SI no prefix");
    check_eq(format_compact(1234567.0), "1.2M", "compact");
    check_eq(format_compact(999999.0), "1M", "compact carries");
    check_eq(format_compact(2500.0, 1, true), "2.5 thousand", "compact long");
    check_eq(format_bytes(512), "512 B", "bytes small");
    check_eq(format_bytes(1536), "1.5 KiB", "KiB");
    check_eq(format_bytes(1500000, ByteUnits::Si), "1.5 MB", "SI bytes");
    check_eq(format_bytes(u64{1} << 40), "1 TiB", "TiB");
    check_eq(format_bytes(1048575), "1 MiB", "bytes carry into the next unit");
    check_eq(format_bitrate(12500000.0), "12.5 Mbit/s", "bitrate");
    check_eq(format_frequency(44100.0), "44.1 kHz", "frequency");
    check_eq(format_ordinal(1), "1st", "1st");
    check_eq(format_ordinal(22), "22nd", "22nd");
    check_eq(format_ordinal(113), "113th", "113th");
    check_eq(format_ordinal(-3), "-3rd", "-3rd");
    check_eq(format_roman(2026), "MMXXVI", "roman");
    check_eq(format_roman(4, true), "iv", "roman lowercase");
    check(parse_roman("MMXXVI").value() == 2026 && parse_roman("iv").value() == 4 && !parse_roman("IIII") && !parse_roman("VX") && !parse_roman("ABC"), "parse roman");
    check_eq(format_words(0), "zero", "words zero");
    check_eq(format_words(123456), "one hundred twenty-three thousand four hundred fifty-six", "words");
    check_eq(format_words(-21), "minus twenty-one", "words negative");
    check_eq(format_words(1000000000000ll), "one trillion", "words scale");
    check_eq(format_words(u128{1} << 100), "one nonillion two hundred sixty-seven octillion six hundred fifty septillion six hundred sextillion "
                                          "two hundred twenty-eight quintillion two hundred twenty-nine quadrillion four hundred one trillion "
                                          "four hundred ninety-six billion seven hundred three million two hundred five thousand three hundred seventy-six",
             "words of a 128-bit number");
    check_eq(format_ordinal_words(23), "twenty-third", "ordinal words");
    check_eq(format_ordinal_words(100), "one hundredth", "ordinal words hundred");
    check_eq(format_ordinal_words(12), "twelfth", "ordinal words twelfth");
    check_eq(format_ordinal_words(40), "fortieth", "ordinal words y");

    // ---- integers and floats in styles ----
    IntegerStyle hex;
    hex.base = 16;
    hex.prefix = true;
    hex.uppercase = true;
    hex.group_size = 4;
    hex.min_digits = 8;
    check_eq(format_integer(0xDEADBEEFu, hex), "0xDEAD_BEEF", "hex with groups");
    IntegerStyle bin;
    bin.base = 2;
    bin.prefix = true;
    bin.min_digits = 8;
    bin.group_size = 4;
    check_eq(format_integer(0xA5, bin), "0b1010_0101", "binary");
    IntegerStyle wide;
    wide.base = 16;
    check_eq(format_integer(u128{1} << 100, wide), "10000000000000000000000000", "128-bit hex");
    check_eq(format_integer(-255, wide), "-ff", "negative hex");
    IntegerStyle padded;
    padded.width = 6;
    padded.fill = U'0';
    padded.show_plus = true;
    check_eq(format_integer(42, padded), "000+42", "width and plus (fill goes outside the sign)");
    FloatStyle sci;
    sci.format = std::chars_format::scientific;
    sci.precision = 2;
    sci.uppercase = true;
    check_eq(format_float(12345.678, sci), "1.23E+04", "float style");
    FloatStyle point;
    point.format = std::chars_format::fixed;
    point.precision = 0;
    point.show_point = true;
    check_eq(format_float(3.0, point), "3.", "show point");
    check_eq(format_hex_float(3.0), "0x1.8p+1", "hexfloat");

    // ---- money ----
    using namespace Currencies;
    check_eq(format_money(123456, USD), "$1,234.56", "dollars");
    check_eq(format_money(-123456, USD), "-$1,234.56", "negative dollars");
    check_eq(format_money(5, USD), "$0.05", "cents");
    check_eq(format_money(123456, EUR, MoneyFormat{NumberFormat::de_de()}), "\u20AC1.234,56", "euro with German separators");
    check_eq(format_money(12345600, JPY), "\u00A512,345,600", "yen has no minor unit");
    check_eq(format_money(1234567, KWD), "KWD 1,234.567", "three decimals");
    check_eq(format_money(1234567, BRL), "R$ 12,345.67", "spaced symbol");
    check_eq(format_money(123456, SEK, MoneyFormat{NumberFormat::ru_ru()}), "1\u00A0234,56 kr", "after placement");
    MoneyFormat parens;
    parens.negative = MoneyNegative::Parentheses;
    check_eq(format_money(-1050, USD, parens), "($10.50)", "accounting negatives");
    MoneyFormat after_symbol;
    after_symbol.negative = MoneyNegative::MinusAfterSymbol;
    check_eq(format_money(-1050, USD, after_symbol), "$-10.50", "minus after the symbol");
    MoneyFormat code;
    code.display = MoneyDisplay::Code;
    check_eq(format_money(100, USD, code), "USD 1.00", "code");
    MoneyFormat name;
    name.display = MoneyDisplay::Name;
    check_eq(format_money(100, USD, name), "1.00 dollar", "name singular");
    check_eq(format_money(250, USD, name), "2.50 dollars", "name plural");
    MoneyFormat hide;
    hide.hide_zero_minor = true;
    check_eq(format_money(1200, USD, hide), "$12", "hide zero minor");
    check_eq(format_money(1250, USD, hide), "$12.50", "keep minor");
    check_eq(format_minor_units(123456, 2), "1,234.56", "minor units");
    check_eq(format_minor_units(i256{123456789} * i256{1000000000000000000ll}, 8), "1,234,567,890,000,000,000.00000000", "256-bit minor units");

    Money64 price = Money64::from_major(USD, 19, 99);
    check(price.minor_units() == 1999 && price.whole() == 19 && price.fraction() == 99, "from_major");
    Money64 total = price * 3 + Money64::from_minor(USD, 1);
    check_eq(total.format(), "$59.98", "arithmetic");
    check((total - total).is_zero() && (-total).is_negative() && (-total).abs() == total, "sign helpers");
    check_eq(Money64::from_major(USD, -5, 25).format(), "-$5.25", "negative from_major");
    check_eq(price.basis_points(825).format(), "$1.65", "8.25% of $19.99 = $1.6492 -> $1.65");
    check_eq(price.scaled(1, 3).format(), "$6.66", "a third");
    check_eq(price.scaled(1, 2, RoundingMode::HalfUp).format(), "$10.00", "half up of 999.5");
    check_eq(price.scaled(1, 2, RoundingMode::HalfEven).format(), "$10.00", "half even of 999.5 goes to the even 1000");
    check_eq(price.scaled(1, 2, RoundingMode::Down).format(), "$9.99", "down");
    const auto shares = Money64::from_minor(USD, 100).split(3);
    check(shares.size() == 3 && shares[0].minor_units() == 34 && shares[1].minor_units() == 33 && shares[2].minor_units() == 33, "split hands out the leftover");
    const std::vector<i64> ratios{70, 30};
    const auto parts = Money64::from_minor(USD, 1001).allocate(ratios);
    check(parts[0].minor_units() + parts[1].minor_units() == 1001 && parts[0].minor_units() == 701 && parts[1].minor_units() == 300, "allocate by ratio");
    check_eq(Money64::from_minor(USD, 10000).converted(JPY, 150, 1).format(), "\u00A515,000", "convert to a currency with no minor unit");
    check_eq(Money64::from_minor(JPY, 15000).converted(USD, 1, 150).format(), "$100.00", "convert from yen");

    bool threw = false;
    try {
        (void)(Money64::from_minor(USD, 1) + Money64::from_minor(EUR, 1));
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    check(threw, "mixing currencies throws");
    threw = false;
    try {
        (void)(Money32::from_minor(USD, 2'000'000'000) + Money32::from_minor(USD, 2'000'000'000));
    } catch (const std::overflow_error &) {
        threw = true;
    }
    check(threw, "32-bit overflow is caught");
    const Money128 big = Money128::from_minor(BTC, i128{21'000'000} * 100'000'000);
    check_eq(big.format(), "\u20BF21,000,000.00000000", "bitcoin supply in 128 bits");
    const Money256 huge = Money256::from_minor(USD, i256{1} << 150);
    check_eq((huge + huge).format(MoneyFormat{NumberFormat::plain()}), "$" + to_ustring((i256{1} << 151) / i256{100}) + "." + to_ustring((i256{1} << 151) % i256{100}), "256-bit money");
    check(big.cast<i256>().minor_units() == i256{2100000000000000ll}, "cast widens");
    threw = false;
    try {
        (void)big.cast<i32>();
    } catch (const std::overflow_error &) {
        threw = true;
    }
    check(threw, "cast narrowing is checked");
    check_eq(Money64::from_minor(USD, 12345).in_words(), "one hundred twenty-three dollars and forty-five cents", "money in words");
    check_eq(Money64::from_minor(USD, 101).in_words(), "one dollar and one cent", "singular money words");
    check_eq(Money64::from_minor(USD, 45).in_words(), "forty-five cents", "cents only");
    check_eq(Money64::from_minor(USD, 0).in_words(), "zero dollars", "zero money words");
    check(Money64::parse("$1,234.56", USD).value().minor_units() == 123456, "parse money");
    check(Money64::parse("(12.00)", USD).value().minor_units() == -1200 && Money64::parse("-$5", USD).value().minor_units() == -500 &&
              Money64::parse("12.5 USD", USD).value().minor_units() == 1250,
          "parse variants");
    check(Money64::parse("1.234,56 \u20AC", EUR, NumberFormat::de_de()).value().minor_units() == 123456, "parse German euro");
    check(!Money64::parse("$1.239", USD) && !Money64::parse("abc", USD) && !Money64::parse("", USD), "parse errors");
    check(Currencies::find("usd") == &USD && Currencies::find("xxx") == nullptr, "currency lookup");

    // ---- time ----
    check_eq(format_duration(3723.0), "1h 2m 3s", "duration compact");
    check_eq(format_duration(90061.0, DurationStyle::Long), "1 day, 1 hour, 1 minute and 1 second", "duration long");
    check_eq(format_duration(3723.5, DurationStyle::Clock, 1), "01:02:03.5", "duration clock");
    check_eq(format_duration(90061.0, DurationStyle::Clock), "25:01:01", "clock folds days");
    check_eq(format_duration(93784.0, DurationStyle::Iso8601), "P1DT2H3M4S", "iso duration");
    check_eq(format_duration(0.0015), "1.5ms", "milliseconds");
    check_eq(format_duration(0.0000008), "800ns", "nanoseconds");
    check_eq(format_duration(0.0), "0s", "zero");
    check_eq(format_duration(-61.0), "-1m 1s", "negative duration");
    check_eq(format_duration(3723.0, DurationStyle::Compact, 0, 2), "1h 2m", "max units");
    check_eq(format_duration(std::chrono::minutes{90}), "1h 30m", "chrono duration");
    check_eq(format_relative_time(-300.0), "5 minutes ago", "relative past");
    check_eq(format_relative_time(7200.0), "in 2 hours", "relative future");
    check_eq(format_relative_time(2.0), "just now", "just now");
    check_eq(format_relative_time(-86400.0 * 1.2), "yesterday", "yesterday");
    const auto moment = std::chrono::sys_seconds{std::chrono::seconds{1767111600}}; // 2025-12-30 16:20:00 UTC
    check_eq(format_timestamp(moment), "2025-12-30T16:20:00Z", "iso timestamp");
    check_eq(format_timestamp(moment, TimestampStyle::Http), "Tue, 30 Dec 2025 16:20:00 GMT", "http date");
    check_eq(format_timestamp(moment, TimestampStyle::FileName), "2025-12-30_16-20-00", "file name");
    check_eq(format_timestamp(moment, TimestampStyle::LongDate), "December 30, 2025", "long date");
    std::tm tm{};
    tm.tm_year = 125;
    tm.tm_mon = 11;
    tm.tm_mday = 30;
    check_eq(format_time(tm, "%Y/%m/%d"), "2025/12/30", "strftime");
    check(parse_time("2025-12-30", "%Y-%m-%d").value().tm_mday == 30 && !parse_time("nope", "%Y-%m-%d"), "get_time");

    // ---- words, lists ----
    const std::vector<std::string> one{"a"}, two{"a", "b"}, three{"a", "b", "c"};
    check_eq(format_list(one), "a", "list one");
    check_eq(format_list(two), "a and b", "list two");
    check_eq(format_list(three), "a, b, and c", "oxford");
    check_eq(format_list(three, ListStyle::Or, false), "a, b or c", "or without oxford");
    check_eq(format_list(three, ListStyle::Plain), "a, b, c", "plain");
    check_eq(pluralize(1, "box"), "box", "singular");
    check_eq(pluralize(2, "box"), "boxes", "es");
    check_eq(pluralize(2, "city"), "cities", "ies");
    check_eq(pluralize(2, "day"), "days", "vowel y");
    check_eq(pluralize(2, "mouse", "mice"), "mice", "irregular");
    check_eq(format_count(1234, "item"), "1,234 items", "count");
    check_eq(format_count(1, "item"), "1 item", "count one");
    check_eq(format_bool(true, BoolStyle::YesNo, true), "Yes", "bool");
    check_eq(format_bool(false, BoolStyle::OnOff), "off", "bool off");
    check_eq(format_bool(true, BoolStyle::CheckCross), "\u2713", "bool check");
    check_eq(format_ipv4(0xC0A80001), "192.168.0.1", "ipv4");
    const std::array<u8, 6> mac{0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01};
    check_eq(format_mac(mac), "de:ad:be:ef:00:01", "mac");
    const std::array<u8, 16> uuid{0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    check_eq(format_uuid(uuid), "12345678-9abc-def0-1122-334455667788", "uuid");
    const std::array<u8, 5> dump_bytes{'H', 'i', 0x00, 0xFF, '!'};
    check_eq(hexdump(dump_bytes, 8), ("00000000  48 69 00 ff 21 " + std::string(9, ' ') + " |Hi..!|\n").c_str(), "hexdump");

    // ---- escapes and encodings ----
    check_eq(quoted("say \"hi\"\\"), "\"say \\\"hi\\\"\\\\\"", "quoted");
    check(unquoted("\"say \\\"hi\\\"\"").value() == "say \"hi\"" && !unquoted("no quotes") && !unquoted("\"bad\"quote\""), "unquoted");
    check_eq(escape_c("a\tb\n\"\x01\xC3\xA9"), "a\\tb\\n\\\"\\x01\xC3\xA9", "escape_c");
    check_eq(escape_c("\xC3\xA9\xF0\x9F\x98\x80", true), "\\u00e9\\U0001f600", "escape_c ascii only");
    check(unescape_c("a\\tb\\x41\\u00e9\\101").value() == "a\tbA\xC3\xA9" "A", "unescape_c");
    check(!unescape_c("\\q") && !unescape_c("\\0") && !unescape_c("end\\"), "unescape_c errors");
    check_eq(json_quote("a\"b\n\x01"), "\"a\\\"b\\n\\u0001\"", "json");
    check(unescape_json("a\\u00e9\\ud83d\\ude00\\n").value() == "a\xC3\xA9\xF0\x9F\x98\x80\n" && !unescape_json("\\ud83d") && !unescape_json("\\x"), "unescape_json");
    check_eq(escape_html("<a href=\"x\">T&C's</a>"), "&lt;a href=&quot;x&quot;&gt;T&amp;C&#39;s&lt;/a&gt;", "html escape");
    check_eq(unescape_html("&lt;p&gt; &amp; &#65;&#x42; &copy; &unknown; &"), "<p> & AB \xC2\xA9 &unknown; &", "html unescape");
    check_eq(url_encode("a b&c=d/\xC3\xA9"), "a%20b%26c%3Dd%2F%C3%A9", "url component");
    check_eq(url_encode("/path with space?x=1", false), "/path%20with%20space?x=1", "url path");
    check_eq(url_encode("a b", true, true), "a+b", "url plus");
    check(url_decode("a%20b%C3%A9+c").value() == "a b\xC3\xA9+c" && url_decode("a+b", true).value() == "a b" && !url_decode("%G1") && !url_decode("%C3") && !url_decode("%"),
          "url decode");
    const std::string hello = "Hello, World!";
    const std::span<const u8> hello_bytes{reinterpret_cast<const u8 *>(hello.data()), hello.size()};
    check_eq(base64_encode(hello_bytes), "SGVsbG8sIFdvcmxkIQ==", "base64");
    check_eq(base64_encode(hello_bytes, false, false), "SGVsbG8sIFdvcmxkIQ", "base64 unpadded");
    check_eq(base64_encode(std::span<const u8>{hello_bytes.data(), 2}, true), "SGU=", "base64 short");
    check(base64_decode("SGVsbG8sIFdvcmxkIQ==").value().size() == 13 && base64_decode("SGVsbG8sIFdvcmxkIQ").value().size() == 13 && !base64_decode("SGV$") &&
              !base64_decode("S") && base64_decode("").value().empty(),
          "base64 decode");
    check_eq(base64_encode_text("\xC3\xA9"), "w6k=", "base64 text");
    check_eq(base64_encode(std::span<const u8>{reinterpret_cast<const u8 *>("\xFB\xFF"), 2}, true), "-_8=", "url-safe base64");
    check_eq(hex_encode(hello_bytes.subspan(0, 3), true), "48656C", "hex");
    check(hex_decode("48656c").value() == std::vector<u8>({0x48, 0x65, 0x6C}) && !hex_decode("4") && !hex_decode("zz"), "hex decode");

    // ---- case styles ----
    check_eq(to_snake_case("HTTPServer2Go"), "http_server2_go", "snake");
    check_eq(to_snake_case("helloWorld fooBar"), "hello_world_foo_bar", "snake from camel and spaces");
    check_eq(to_kebab_case("Hello World"), "hello-world", "kebab");
    check_eq(to_camel_case("hello_world-foo bar"), "helloWorldFooBar", "camel");
    check_eq(to_pascal_case("hello_world"), "HelloWorld", "pascal");
    check_eq(to_screaming_snake_case("helloWorld"), "HELLO_WORLD", "screaming");
    check_eq(to_title_case("the quick BROWN fox"), "The Quick Brown Fox", "title");
    check_eq(to_sentence_case("hELLO wORLD. tHIS is it"), "Hello world. This is it", "sentence");
    check_eq(capitalize("élan vital"), "Élan vital", "capitalize");
    check_eq(swap_case("Hello Ä"), "hELLO ä", "swap");
    check(split_words("fooBar_baz").size() == 3 && is_letter(U'é') && is_letter(U'日') && !is_letter(U'1') && !is_letter(U'!'), "words and letters");

    // ---- layout ----
    check_eq(truncate_middle("/usr/local/share/file.txt", 15), "/usr/lo\u2026ile.txt", "truncate middle");
    check_eq(truncate_middle("short", 15), "short", "truncate middle short");
    check_eq(wrap_text("the quick brown fox jumps over the lazy dog", 15), "the quick brown\nfox jumps over\nthe lazy dog", "wrap");
    check_eq(wrap_text("abcdefghij", 4), "abcd\nefgh\nij", "wrap long word");
    check_eq(wrap_text("a b\n\nc", 10), "a b\n\nc", "wrap keeps blank lines");
    check_eq(indent_text("a\n\nb"), "    a\n\n    b", "indent");
    check_eq(dedent_text("    a\n      b\n\n    c"), "a\n  b\n\nc", "dedent");
    check_eq(align_left("é", 3, U'.'), "é..", "align left");
    check_eq(align_right("é", 3, U'.'), "..é", "align right");
    check_eq(align_center("é", 4, U'.'), ".é..", "align center");
    const std::vector<std::vector<UString>> table{{"Name", "Qty"}, {"Apple", "3"}, {"Kiwi", "12"}};
    const std::array<Align, 2> aligns{Align::Left, Align::Right};
    check_eq(format_table(table, aligns), "Name   Qty\n-----  ---\nApple    3\nKiwi    12\n", "plain table");
    check_eq(format_table(table, aligns, TableStyle::Markdown), "| Name  | Qty |\n| ----- | --: |\n| Apple |   3 |\n| Kiwi  |  12 |\n", "markdown table");
    check(format_table(table, aligns, TableStyle::Box).starts_with(std::string_view{"\u250C"}), "box table");

    // ---- locale, truncation ----
    check_eq(uformat_truncated(5, "{}", 123456789), "12345", "format truncated");
    check_eq(uformat_locale(std::locale::classic(), "{:L}", 1234567), "1234567", "classic locale has no grouping");

    // ---- std::string twins ----
    check(StdText::format_number(1234567) == "1,234,567" && StdText::format_money(123456, USD) == "$1,234.56" && StdText::to_snake_case("HelloWorld") == "hello_world" &&
              StdText::format_bytes(2048) == "2 KiB",
          "std::string twins");

    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
