// `Value` is what code written in different languages hands each other. This checks the C++ reference codec against the vector list every other
// language's codec is checked against (FFI/tests/bindings/value_vectors.txt: decode to the canonical text, re-encode to the same bytes, refuse the bad
// ones), and the C++ API on top of it: building, lookup, the numeric conversion, depth and duplicate-key limits on the encoding side, and hostile input.

#include <Foundation/Foundation.hpp>
#include <Foundation/Value.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

    using namespace SFT::Foundation;

    int g_failures = 0;

    void check(bool condition, const std::string &message) {
        if (!condition) {
            log_error("FAILED: {}", message);
            ++g_failures;
        }
    }

    std::vector<u8> from_hex(const std::string &hex) {
        std::vector<u8> out;
        for (usize i = 0; i + 1 < hex.size(); i += 2) {
            out.push_back(static_cast<u8>(std::stoi(hex.substr(i, 2), nullptr, 16)));
        }
        return out;
    }

    std::vector<std::string> split(const std::string &line) {
        std::vector<std::string> parts;
        usize start = 0;
        while (start <= line.size()) {
            const usize end = line.find(' ', start);
            parts.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
        return parts;
    }

    void run_vectors() {
        const std::filesystem::path vectors = std::filesystem::path{__FILE__}.parent_path().parent_path().parent_path() / "FFI" / "tests" / "bindings" / "value_vectors.txt";
        std::ifstream in{vectors};
        check(in.good(), "the shared vector file opens: " + vectors.string());
        std::string line;
        int ok = 0;
        int bad = 0;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') {
                continue;
            }
            const auto parts = split(line);
            if (parts[0] == "ok" && parts.size() == 4) {
                const auto bytes = from_hex(parts[2]);
                const auto value = Value::decode(bytes);
                check(value.has_value(), "decodes: " + parts[1] + (value ? "" : " (" + value.error().message + ")"));
                if (!value) {
                    continue;
                }
                check(value->canonical_text() == parts[3], "canonical text of " + parts[1] + ": " + value->canonical_text() + " vs " + parts[3]);
                const auto again = value->encode();
                check(again.has_value() && *again == bytes, "re-encodes to the same bytes: " + parts[1]);
                ++ok;
            } else if (parts[0] == "bad" && parts.size() == 3) {
                const auto value = Value::decode(from_hex(parts[2]));
                check(!value.has_value(), "refuses: " + parts[1]);
                ++bad;
            }
        }
        check(ok >= 20 && bad >= 20, "the vector file has its cases (" + std::to_string(ok) + " ok, " + std::to_string(bad) + " bad)");
    }

    void run_api() {
        Value v = Value::map();
        v.set("name", "enemy.7").set("hp", 120).set("pos", Value::array().push(1.5).push(-2.0).push(0)).set("alive", true);
        check(v.find("hp") && v.find("hp")->as_int() && *v.find("hp")->as_int() == 120, "find returns an integer");
        check(v.find("missing") == nullptr, "find on a missing key is null");
        check(v.find("name")->as_int() == nullptr && v.find("name")->as_string() != nullptr, "typed access never converts between kinds");
        v.set("hp", 100);
        check(*v.find("hp")->as_int() == 100 && v.as_map()->size() == 4, "set replaces a key in place");
        f64 storage = 0;
        check(v.find("hp")->number_as_float(storage) != nullptr && storage == 100.0, "an integer reads as a float");
        check(v.find("name")->number_as_float(storage) == nullptr, "a string does not");

        const auto bytes = v.encode();
        check(bytes.has_value() && Value::looks_encoded(*bytes), "an encoded value looks encoded");
        const std::string text = "hello";
        check(!Value::looks_encoded(std::span<const u8>{reinterpret_cast<const u8 *>(text.data()), text.size()}), "plain text does not");
        const auto back = Value::decode(*bytes);
        check(back.has_value() && *back == v, "a value survives a round trip");

        Value deep;
        for (int i = 0; i < 70; ++i) {
            Value outer = Value::array();
            outer.push(std::move(deep));
            deep = std::move(outer);
        }
        check(!deep.encode().has_value(), "encoding refuses nesting past max_depth");
        std::vector<u8> sink{1, 2, 3};
        check(!deep.encode_into(sink).has_value() && sink.size() == 3, "a failed encode leaves the caller's buffer as it was");

        Value::Map duplicate;
        duplicate.emplace_back("a", Value{1});
        duplicate.emplace_back("a", Value{2});
        check(!Value{std::move(duplicate)}.encode().has_value(), "encoding refuses a repeated key");

        Value nan{std::bit_cast<f64>(u64{0x7FF8000000000001ull})};
        const auto nan_bytes = nan.encode();
        const auto nan_back = nan_bytes ? Value::decode(*nan_bytes) : std::unexpected(ValueError{});
        check(nan_back.has_value() && nan_back->canonical_text() == nan.canonical_text(), "a NaN payload survives");

        const auto error = Value::decode(std::vector<u8>{0xF0, 0x53, 0x56, 0x01, 0x07, 0xFF, 0xFF, 0xFF, 0xFF});
        check(!error.has_value() && error.error().offset >= 4, "a hostile count is refused with an offset into the input");
    }

} // namespace

int main() {
    run_vectors();
    run_api();
    if (g_failures != 0) {
        log_error("ValueTest: {} check(s) failed", g_failures);
        return EXIT_FAILURE;
    }
    log_trace("ValueTest: all checks passed");
    return EXIT_SUCCESS;
}
