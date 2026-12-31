// UText.hpp: the std::string toolbox rebuilt on UString/ustr -- formatting, numbers <-> text, parsing, case, trim/split/join/pad/replace, streams,
// lossy conversion, and the transparent key functors.

#include <Foundation/Foundation.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>

namespace {
    int g_failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            SFT::Foundation::log_error("FAILED: {}", message);
            ++g_failures;
        }
    }
} // namespace

int main() {
    using namespace SFT::Foundation;
    using namespace SFT::Foundation::Literals;

    // ---- formatting ----
    const UString name = "Zoë";
    check(uformat("{} is {} ({:>6.2f}) {}", name, 42, 3.14159, 1.5_f16) == "Zoë is 42 (  3.14) 1.5", "uformat with UString, ints, floats and f16");
    UString appended = "x=";
    uformat_to(appended, "{:#x}", 255);
    check(appended == "x=0xff", "uformat_to appends");
    check(uformat_size("{}{}", 12, "ab") == 4, "uformat_size");
    check(uformat_runtime("{1}-{0}", 1, 2) == "2-1", "uformat_runtime");
    check(uformat("{}", std::string{"a\xFFz"}) == "a\xEF\xBF\xBDz", "invalid bytes from a std::string become U+FFFD");
    check(uformat("{:>5}", ustr{"é"}) == "    é", "width counts scalars");

    // ---- numbers to text ----
    check(to_ustring(true) == "true" && to_ustring(-17) == "-17" && to_ustring(255u, 16) == "ff" && to_ustring(i8{-5}) == "-5", "built-in integers and bases");
    check(to_ustring(u128{1} << 100) == "1267650600228229401496703205376", "u128");
    check(to_ustring(-(i128{1} << 100)) == "-1267650600228229401496703205376" && to_ustring(i128{-255}, 16) == "-ff", "i128");
    check(to_ustring(u256{1} << 200) == "1606938044258990275541962092341162602522202993782792835301376", "u256");
    check(to_ustring(i256{-5}) == "-5" && to_ustring(u256{0}) == "0", "i256 and zero");
    check(to_ustring(1.5f) == "1.5" && to_ustring(0.1) == "0.1" && to_ustring(0.1_f16) == "0.1" && to_ustring(65504.0_f16) == "65504", "floats read back");
    check(to_ustring(2.5, std::chars_format::fixed, 3) == "2.500", "fixed precision");
    check(to_ustring(U'é') == "é" && to_ustring("abc") == "abc" && to_ustring(name) == "Zoë", "scalars and text");
    check(to_ustring(std::filesystem::path{"a/b"}) == "a/b" && to_path(ustr{"a/b"}) == std::filesystem::path{"a/b"}, "paths");
    check(to_ustring(1.5_f128) == to_ustring(1.5_f128), "f128 prints");

    // ---- parsing ----
    check(parse_number<int>("-123").value() == -123 && parse_number<u8>("255").value() == 255, "parse ints");
    check(parse_number<u8>("256").error() == ParseError::OutOfRange && parse_number<i8>("-129").error() == ParseError::OutOfRange, "range");
    check(parse_number<i8>("-128").value() == -128 && parse_number<u64>("18446744073709551615").value() == ~u64{0}, "limits");
    check(parse_number<u8>("-1").error() == ParseError::InvalidDigit && parse_number<int>("").error() == ParseError::Empty &&
              parse_number<int>("12x").error() == ParseError::TrailingText && parse_number<int>("x").error() == ParseError::InvalidDigit,
          "errors");
    check(parse_number<int>("ff", 16).value() == 255 && parse_number<int>("0x1F", 0).value() == 31 && parse_number<int>("0b101", 0).value() == 5 &&
              parse_number<int>("0o17", 0).value() == 15 && parse_number<int>("zz", 36).value() == 1295 && parse_number<int>("1", 1).error() == ParseError::InvalidBase,
          "bases and prefixes");
    check(parse_number<int>("+7").value() == 7, "plus sign");
    const auto prefix = parse_number_prefix<int>("42 apples");
    check(prefix && prefix->value == 42 && prefix->bytes == 2, "prefix parse");
    check(parse_number<u128>("340282366920938463463374607431768211455").value() == ~u128{0} &&
              parse_number<u128>("340282366920938463463374607431768211456").error() == ParseError::OutOfRange,
          "u128 limits");
    check(parse_number<i128>("-170141183460469231731687303715884105728").value() == -(i128{1} << 127), "i128 min");
    check(parse_number<u256>(to_ustring(u256{1} << 200)).value() == (u256{1} << 200), "u256 round trip");
    check(parse_number<i256>("-5").value() == i256{-5} && parse_number<i256>(to_ustring(-(i256{1} << 200))).value() == -(i256{1} << 200) &&
              parse_number<i256>("57896044618658097711785492504343953926634992332820282019728792003956564819968").error() == ParseError::OutOfRange,
          "i256 parses, round-trips and has a limit");
    check(parse_number<f64>("2.5e3").value() == 2500.0 && parse_number<f32>("-0.5").value() == -0.5f && parse_number<f64>("1e999").error() == ParseError::OutOfRange,
          "floats");
    check(parse_number<f16>("0.1").value() == 0.1_f16 && parse_number<f16>("70000").error() == ParseError::OutOfRange, "f16");
    check(static_cast<f64>(parse_number<f128>("1.25").value()) == 1.25 && static_cast<f64>(parse_number<f256>("-2.5e2").value()) == -250.0 &&
              static_cast<f64>(parse_number<f128>("0x1.8p1").value()) == 3.0 && isinf(parse_number<f128>("inf").value()),
          "f128/f256");
    check(parse_number<f64>("1.5abc").error() == ParseError::TrailingText && parse_number_prefix<f64>("1.5abc")->bytes == 3, "float prefix");
    check(parse_bool("Yes").value() && !parse_bool("OFF").value() && parse_bool("maybe").error() == ParseError::InvalidDigit, "bool");

    // ---- case ----
    check(to_lower("ÀÉÎ ΑΒΓ ДЖЗ Straße") == "àéî αβγ джз straße" && to_upper("àéî αβγ джз straße") == "ÀÉÎ ΑΒΓ ДЖЗ STRAßE", "simple case mapping");
    check(ascii_to_upper("aé") == "Aé" && equals_ignore_case("Éa", "éA") && !equals_ignore_case("a", "b") && equals_ignore_ascii_case("AbC", "aBc"), "case compare");
    check(compare_ignore_case("a", "B") < 0 && compare_ignore_case("b", "A") > 0, "ordering ignores case");
    check(to_lower(U'Ä') == U'ä' && to_upper(U'ÿ') == U'Ÿ' && is_whitespace(U'　') && !is_whitespace(U'a') && is_ascii_hex_digit(U'F'), "scalars");

    // ---- trim, prefixes ----
    const UString padded = "　 \thello wörld \n";
    check(trim(padded) == "hello wörld" && trim_start(padded) == "hello wörld \n" && trim_end(padded) == "　 \thello wörld", "trim");
    check(trim_chars("--ä--", "-") == "ä" && trim_chars_start("xxa", "x") == "a" && trim_chars_end("axx", "x") == "a", "trim_chars");
    check(without_prefix(name, "Zo") == "ë" && without_suffix(name, "ë") == "Zo" && without_prefix(name, "no") == "Zoë", "prefix/suffix");
    check(is_blank("  \t") && is_blank("") && !is_blank(" a "), "is_blank");

    // ---- split, join ----
    const std::vector<UString> pieces = split("a,,b,c", ",");
    check(pieces.size() == 4 && pieces[1].empty() && pieces[3] == "c", "split");
    check(split("a,,b", ",", 0, true).size() == 2 && split("a,b,c", ",", 2).size() == 2 && split("a,b,c", ",", 2)[1] == "b,c", "split limits");
    check(split("héé", "").size() == 3, "split into scalars");
    check(split_whitespace("  a \t b\n　c ").size() == 3 && split_lines("a\r\nb\rc\n").size() == 3 && split_lines("").empty(), "whitespace and lines");
    usize pieces_seen = 0;
    split_each("x;y;z", ";", [&](const ustr &piece) { pieces_seen += piece.size(); });
    check(pieces_seen == 3, "split_each");
    const auto once = split_once("key=value=x", "=");
    check(once && once->first == "key" && once->second == "value=x" && !split_once("nokey", "="), "split_once");
    check(join(pieces, "|") == "a||b|c" && join(std::vector<std::string>{"x", "y"}, ", ") == "x, y", "join");

    // ---- shaping ----
    check(repeat_text("ab", 3) == "ababab" && pad_start("é", 3, U'*') == "**é" && pad_end("é", 3) == "é  " && pad_center("é", 4, U'-') == "-é--", "repeat and pad");
    check(truncate("héllo wörld", 6) == "héllo…" && truncate("hi", 6) == "hi" && truncate("héllo", 3, "..") == "h..", "truncate");
    check(replaced("a-b-c", "-", "+") == "a+b+c" && replaced("a-b-c", "-", "", 1) == "ab-c" && reversed("aé😀") == "😀éa", "replace and reverse");
    check(count_matches("aaaa", "aa") == 2 && scalar_count("aé😀") == 3, "count");

    // ---- streams ----
    std::istringstream input{"  word1 wörld2\nline two\n"};
    UString first;
    UString second;
    UString line;
    input >> first >> second;
    getline(input, line); // the rest of line 1 (empty)
    getline(input, line);
    check(first == "word1" && second == "wörld2" && line == "line two", "operator>> and getline");
    UStringBuilder builder;
    builder << "n=" << 5 << ' ' << 1.5_f16 << ' ' << name << ' ' << U'ß';
    builder.append(" {:03}", 7);
    check(builder.str() == "n=5 1.5 Zoë ß 007", "UStringBuilder");

    // ---- lossy and files ----
    check(from_utf8_lossy("ok\xC3(\xF0\x9F\x98") == "ok\xEF\xBF\xBD(\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD", "lossy conversion keeps valid text") ;
    check(from_utf8_lossy(std::string_view{"a\0b", 3}) == "a\xEF\xBF\xBD" "b", "NUL is replaced");
    const auto path = std::filesystem::temp_directory_path() / "sturdy_utext_test.txt";
    { std::ofstream{path, std::ios::binary} << "\xEF\xBB\xBFh\xC3\xA9llo"; }
    check(read_file_to_ustring(path).value() == "héllo", "read_file_to_ustring drops the BOM");
    { std::ofstream{path, std::ios::binary} << "bad\xFF"; }
    check(!read_file_to_ustring(path) && read_file_to_ustring_lossy(path).value() == "bad\xEF\xBF\xBD", "invalid file");
    std::filesystem::remove(path);
    check(!read_file_to_ustring(path), "missing file");

    // ---- keys ----
    std::unordered_map<UString, int, UTextHash, UTextEqual> table;
    table["Zoë"] = 1;
    const ustr key{"Zoë"};
    check(table.find(key) != table.end() && table.find(std::string_view{"Zoë"}) != table.end() && table.find("nope") == table.end(), "transparent hash lookup");
    std::unordered_map<UString, int, UTextIHash, UTextIEqual> insensitive;
    insensitive["Zoë"] = 2;
    check(insensitive.find("ZOË") != insensitive.end(), "case-insensitive lookup");
    std::map<UString, int, UTextLess> ordered{{"b", 1}, {"a", 2}};
    check(ordered.find("a") != ordered.end() && ordered.begin()->first == "a", "transparent ordered lookup");
    check("abc"_us + "d"_ustr == "abcd", "literals");

    bool threw = false;
    try {
        const std::string bad = "a\xFF";
        (void)trim(bad);
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    check(threw, "invalid std text is rejected");

    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
