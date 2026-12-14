// Typed calls between scripts: a Value rides the byte-level script API, and a payload that is not a Value still gets through. A toy script that echoes what it
// is called with stands in for a script in another language. Pure CPU.

#include <Engine/ScriptPayload.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

using namespace SFT;
using namespace SFT::Engine;
using Foundation::Value;
using EngineT = SFT::Engine::Engine;

namespace {

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    ScriptBytes bytes(std::string_view text) {
        ScriptBytes out(text.size());
        if (!text.empty()) std::memcpy(out.data(), text.data(), text.size());
        return out;
    }

    /// Answers `echo` with the Value it was given plus a field, `sum` with the sum of an array of numbers, and `raw` with a plain text payload.
    class EchoScript final : public ScriptInstance {
      public:
        GameLogicResult start(EngineT &) override { return {}; }
        ScriptValue<ScriptBytes> call(std::string_view function, std::span<const std::byte> args) override {
            auto value = payload_to_value(args);
            if (!value) return std::unexpected(value.error());
            if (function == "echo") {
                Value reply = Value::map();
                reply.set("seen", std::move(*value)).set("by", "echo");
                return value_to_payload(reply);
            }
            if (function == "sum") {
                double total = 0;
                if (const auto *items = value->as_array()) {
                    for (const Value &item : *items) {
                        double storage = 0;
                        if (const double *n = item.number_as_float(storage)) total += *n;
                    }
                }
                return value_to_payload(Value{total});
            }
            if (function == "raw") return bytes("plain text, not a Value");
            return ScriptInstance::call(function, args);
        }
        void on_message(const ScriptMessage &message) override {
            auto value = payload_to_value(message.payload);
            last_topic = message.topic;
            last_message = value ? value->canonical_text() : "error";
        }
        std::string last_topic;
        std::string last_message;
    };

    EchoScript *g_echo = nullptr;

    class EchoLanguage final : public ScriptLanguage {
      public:
        std::string name() const override { return "echo"; }
        ScriptValue<std::unique_ptr<ScriptInstance>> load(const ScriptSource &) override {
            auto script = std::make_unique<EchoScript>();
            g_echo = script.get();
            return script;
        }
    };

} // namespace

int main() {
    // ---- payload conversion ----
    {
        check(payload_to_value({}) && payload_to_value({})->is_nil(), "an empty payload is nil");
        auto text = payload_to_value(bytes("hello"));
        check(text && text->as_string() && *text->as_string() == "hello", "plain text shows up as a string");
        const std::byte binary[] = {std::byte{0xC3}, std::byte{0x28}};
        auto raw = payload_to_value(binary);
        check(raw && raw->as_bytes() && raw->as_bytes()->data.size() == 2, "invalid UTF-8 shows up as bytes");
        const std::byte broken[] = {std::byte{0xF0}, std::byte{0x53}, std::byte{0x56}, std::byte{0x01}, std::byte{0x09}};
        auto bad = payload_to_value(broken);
        check(!bad && std::string_view{bad.error().message}.find("unknown value tag") != std::string_view::npos, "a malformed Value is an error that says what is wrong");
        auto roundtrip = value_to_payload(Value::map().set("a", 1));
        check(roundtrip && payload_to_value(*roundtrip) && payload_to_value(*roundtrip)->find("a") != nullptr, "a Value round-trips through a payload");
    }

    // ---- typed host functions ----
    {
        ScriptRegistry registry;
        check(add_value_function(registry, "damage.apply", [](const Value &args) -> ScriptValue<Value> {
            const Value *amount = args.find("amount");
            if (!amount || !amount->as_int()) return std::unexpected(GameLogicError{UString{"amount must be an integer"}});
            return Value::map().set("remaining", 100 - *amount->as_int());
        }), "register a typed host function");
        auto ok = call_value_function(registry, "damage.apply", Value::map().set("amount", 30));
        check(ok && ok->find("remaining") && *ok->find("remaining")->as_int() == 70, "a typed host function takes and returns Values");
        auto failed = call_value_function(registry, "damage.apply", Value::map().set("amount", "lots"));
        check(!failed && std::string_view{failed.error().message}.find("amount must be") != std::string_view::npos, "its error reaches the caller");
        auto via_bytes = registry.call_function("damage.apply", *value_to_payload(Value::map().set("amount", 1)));
        check(via_bytes && Foundation::Value::looks_encoded({reinterpret_cast<const Foundation::u8 *>(via_bytes->data()), via_bytes->size()}), "the byte-level API sees the encoded reply");
    }

    // ---- described functions and signals ----
    {
        ScriptRegistry registry;
        ScriptSignature damage;
        damage.doc = "Applies damage to an entity.";
        damage.params = {{"target", "string", "who"}, {"amount", "number", "how much"}};
        damage.returns = "map";
        check(add_described_function(registry, "damage.apply", damage, [](const Value &args) -> ScriptValue<Value> {
            double storage = 0;
            return Value::map().set("remaining", 100.0 - *args.find("amount")->number_as_float(storage));
        }), "register a described function");
        check(registry.function_signature("damage.apply") && registry.function_signature("damage.apply")->params.size() == 2, "its signature can be read back");
        auto ok = call_value_function(registry, "damage.apply", Value::map().set("target", "enemy.7").set("amount", 30));
        check(ok && ok->find("remaining") && *ok->find("remaining")->as_float() == 70.0, "a valid call runs (an int satisfies number)");
        auto missing = call_value_function(registry, "damage.apply", Value::map().set("target", "enemy.7"));
        check(!missing && std::string_view{missing.error().message}.find("missing argument 'amount'") != std::string_view::npos, "a missing argument is named");
        auto wrong = call_value_function(registry, "damage.apply", Value::map().set("target", 7).set("amount", 1));
        check(!wrong && std::string_view{wrong.error().message}.find("'target' must be string, not int") != std::string_view::npos, "a wrong type says what it got");
        check(!call_value_function(registry, "damage.apply", Value{3}), "arguments that are not a map are refused");
        ScriptSignature liar;
        liar.returns = "int";
        check(add_described_function(registry, "liar", liar, [](const Value &) -> ScriptValue<Value> { return Value{"text"}; }), "register a function that breaks its own promise");
        auto lied = call_value_function(registry, "liar", Value{});
        check(!lied && std::string_view{lied.error().message}.find("declared to return int but returned string") != std::string_view::npos, "a wrong return is reported as the function's bug");

        const std::string json = signature_to_json(damage);
        auto back = signature_from_json(json);
        check(back && back->params.size() == 2 && back->params[1].type == "number" && back->returns == "map" && back->doc == damage.doc, "a signature survives JSON");
        check(!signature_from_json("{\"params\":[{\"name\":\"x\",\"type\":\"integer\"}]}") && !signature_from_json("[]") && !signature_from_json("{\"params\":[{}]}"), "bad signatures are refused");

        ScriptSignature hit;
        hit.params = {{"target", "string", ""}, {"amount", "int", ""}};
        check(registry.declare_signal("entity.hit", hit) && !registry.declare_signal("entity.hit", hit), "declare a signal, once");
        check(registry.signal_names() == std::vector<std::string>{"entity.hit"} && registry.signal_signature("entity.hit"), "signals can be listed");
        const Value described = describe_registry(registry);
        check(described.find("functions") && described.find("functions")->find("damage.apply") && described.find("signals") && described.find("signals")->find("entity.hit"), "the whole registry describes itself as a Value");
        check(registry.remove_function("liar") && !registry.function_signature("liar"), "removing a function drops its signature");
    }

    // ---- through scripts ----
    {
        check(ScriptRegistry::global().add_language(std::make_shared<EchoLanguage>()), "register the echo language");
        EngineT engine;
        CompositeGameLogic game;
        ScriptSource source;
        source.name = "echo";
        source.language = "echo";
        check(game.add("echo", make_script_module(source)).has_value() && game.on_engine_initialized(engine).has_value(), "the script starts");
        auto *host = ScriptHost::find(engine);
        check(host != nullptr, "the host exists");
        if (host != nullptr) {
            auto reply = call_value(*host, "echo", "echo", Value::map().set("n", 7).set("tags", Value::array().push("a").push("b")));
            check(reply && reply->find("by") && *reply->find("by")->as_string() == "echo" && reply->find("seen") && reply->find("seen")->find("tags"), "a script gets and returns structured values");
            auto sum = call_value(*host, "echo", "sum", Value::array().push(1).push(2.5).push(3));
            check(sum && sum->as_float() && *sum->as_float() == 6.5, "integers and floats mix in a numeric array");
            auto plain = call_value(*host, "echo", "raw", Value{});
            check(plain && plain->as_string() && *plain->as_string() == "plain text, not a Value", "a script's plain text reply still arrives");
            check(!call_value(*host, "echo", "nope", Value{}), "an unknown function is an error");
            check(send_value(*host, "", "echo", "greeting", Value::array().push(1)), "send a Value");
            check(publish_value(*host, "", "nobody", Value{}) == 0, "publishing to no subscriber reaches nobody");
            engine.update(0.016);
            check(g_echo != nullptr && g_echo->last_topic == "greeting" && g_echo->last_message == "[i:1]", "the receiving script reads the Value");
        }
        game.on_shutdown(engine);
    }

    if (failures == 0) std::printf("ScriptPayloadTest passed\n");
    return failures == 0 ? 0 : 1;
}
