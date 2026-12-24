// The script languages (Lua, JavaScript, Python), each judged by the same contract: the lifecycle, calls by name, a host function, an error that
// contains itself, messages between scripts (including between scripts of different languages), state handed over by a hot reload, and a load that
// fails with the language's own message. Languages the build does not contain are skipped, and the test says which ran.

#include <ScriptLanguages/ScriptLanguages.hpp>

#include <Engine/ScriptPayload.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace SFT;
using namespace SFT::Engine;
using EngineT = SFT::Engine::Engine;

namespace {

    struct EntityMarker {
        int value = 0;
    };

    int failures = 0;
    void check(bool ok, const std::string &what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what.c_str());
            ++failures;
        }
    }

    ScriptBytes bytes(std::string_view text) {
        ScriptBytes out(text.size());
        if (!text.empty()) std::memcpy(out.data(), text.data(), text.size());
        return out;
    }
    std::string text(std::span<const std::byte> data) { return std::string(reinterpret_cast<const char *>(data.data()), data.size()); }
    std::string message_of(const GameLogicError &error) { return std::string(std::string_view{error.message}); }

    /// The same script in each language. `@VERSION@` is replaced per load, so a reload can be told from the original.
    const std::map<std::string, std::string> kScripts = {
        {"lua", R"(
ticks = 0
armed = false
received = ""
function start() host.log("info", "lua script " .. host.name .. " started") end
function update(dt, elapsed, tick)
  ticks = ticks + 1
  if armed then error("boom in update") end
end
function count(args) return tostring(ticks) end
function echo(args) return args end
function twice(args) return host.call("twice", args) end
function fail(args) error("kaboom") end
function arm(args) armed = true; return "" end
function ping(args) host.send(args, "hello", "world"); return "" end
function last(args) return received end
function on_message(from, topic, payload) received = from .. ":" .. topic .. "=" .. payload end
function save_state() return tostring(ticks) end
function restore_state(s) ticks = tonumber(s) end
function version(args) return "@VERSION@" end
)"},
        {"javascript", R"(
var ticks = 0, armed = false, received = "";
function start() { host.log("info", "js script " + host.name + " started"); }
function update(dt, elapsed, tick) { ticks += 1; if (armed) throw new Error("boom in update"); }
function count(args) { return String(ticks); }
function echo(args) { return args; }
function twice(args) { return host.call("twice", args); }
function fail(args) { throw new Error("kaboom"); }
function arm(args) { armed = true; return ""; }
function ping(args) { host.send(args, "hello", "world"); return ""; }
function last(args) { return received; }
function on_message(from, topic, payload) { received = from + ":" + topic + "=" + payload; }
function save_state() { return String(ticks); }
function restore_state(s) { ticks = parseInt(s); }
function version(args) { return "@VERSION@"; }
)"},
        {"python", R"(
ticks = 0
armed = False
received = ""
def start():
    host.log("info", "python script " + host.name + " started")
def update(dt, elapsed, tick):
    global ticks
    ticks += 1
    if armed:
        raise RuntimeError("boom in update")
def count(args): return str(ticks)
def echo(args): return args
def twice(args): return host.call("twice", args)
def fail(args): raise RuntimeError("kaboom")
def arm(args):
    global armed
    armed = True
    return ""
def ping(args):
    host.send(args.decode(), "hello", "world")
    return ""
def last(args): return received
def on_message(sender, topic, payload):
    global received
    received = sender + ":" + topic + "=" + payload.decode()
def save_state(): return str(ticks)
def restore_state(s):
    global ticks
    ticks = int(s)
def version(args): return "@VERSION@"
)"},
    };

#ifndef STURDY_DOTNET_TEST_ASSEMBLY
#define STURDY_DOTNET_TEST_ASSEMBLY ""
#endif

    /// A .NET script is a class in a compiled assembly: the `assembly` and `class` options, and the version as an option.
    ScriptSource dotnet_source(const std::string &name, const std::string &class_name, const std::string &version = "v1") {
        ScriptSource source;
        source.name = name;
        source.language = "dotnet";
        source.options = {{"assembly", STURDY_DOTNET_TEST_ASSEMBLY}, {"class", class_name}, {"version", version}};
        return source;
    }

#ifndef STURDY_JAVA_TEST_CLASSES
#define STURDY_JAVA_TEST_CLASSES ""
#endif

    /// A Java script is a compiled class: its source is the `class` and `classpath` options, and the version travels as an option too.
    ScriptSource java_source(const std::string &name, const std::string &class_name, const std::string &version = "v1") {
        ScriptSource source;
        source.name = name;
        source.language = "java";
        source.options = {{"class", class_name}, {"classpath", STURDY_JAVA_TEST_CLASSES}, {"version", version}};
        return source;
    }

    ScriptSource script(const std::string &language, const std::string &name, const std::string &version) {
        if (language == "java") return java_source(name, "JavaTestScript", version);
        if (language == "dotnet") return dotnet_source(name, "DotNetTestScript", version);
        std::string code = kScripts.at(language);
        for (std::size_t at = code.find("@VERSION@"); at != std::string::npos; at = code.find("@VERSION@", at)) {
            code.replace(at, 9, version);
        }
        ScriptSource source;
        source.name = name;
        source.language = language;
        source.code = bytes(code);
        return source;
    }

    /// A behaviour: one script, many entities. `events` collects what the script saw, so the test can read it back with a call.
    const std::map<std::string, std::string> kEntityScripts = {
        {"lua", R"(
events = ""
function attach(entity, args)
  if args == "refuse" then return false, "lua refuses" end
  events = events .. "attach " .. tostring(entity) .. " " .. args .. ";"
end
function detach(entity) events = events .. "detach " .. tostring(entity) .. ";" end
function update_entity(entity, dt, elapsed, tick) events = events .. "update " .. tostring(entity) .. " " .. tostring(tick) .. ";" end
function log(args) return events end
)"},
        {"javascript", R"(
var events = "";
function attach(entity, args) {
  if (args === "refuse") throw new Error("js refuses");
  events += "attach " + entity + " " + args + ";";
}
function detach(entity) { events += "detach " + entity + ";"; }
function update_entity(entity, dt, elapsed, tick) { events += "update " + entity + " " + tick + ";"; }
function log(args) { return events; }
)"},
        {"python", R"(
events = ""
def attach(entity, args):
    global events
    if args == b"refuse":
        raise RuntimeError("python refuses")
    events += "attach %d %s;" % (entity, args.decode())
def detach(entity):
    global events
    events += "detach %d;" % entity
def update_entity(entity, dt, elapsed, tick):
    global events
    events += "update %d %d;" % (entity, tick)
def log(args): return events
)"},
    };

    /// Typed payloads: the script decodes the Value it was called with, adds to it, and returns a Value. (Python scripts use `sturdy_value.py`, which a script
    /// imports like any module; the adapter itself gives Lua and JavaScript a `value` global.)
    const std::map<std::string, std::string> kValueScripts = {
        {"lua", R"(
function reflect(args)
  local v, err = value.decode(args)
  if v == nil then error(err) end
  v.seen_by = "lua"
  v.items = value.array({1, 2.5, "x"})
  v.empty = value.array()
  v.nothing = value.null
  return value.encode(v)
end
function bad(args) local v, err = value.decode("not a value"); return err end
)"},
        {"javascript", R"(
function reflect(args) {
  var v = value.decode(args);
  v.seen_by = "js";
  v.items = [1, 2.5, "x"];
  v.empty = [];
  v.nothing = null;
  v.big = 9007199254740993n;
  return value.encode(v);
}
function bad(args) { try { value.decode(new Uint8Array([1, 2, 3]).buffer); } catch (e) { return String(e.message); } return "accepted"; }
)"},
    };

    void exercise_values(const std::string &language) {
        EngineT engine;
        CompositeGameLogic game;
        ScriptSource source;
        source.name = "typed";
        source.language = language;
        source.code = (language == "java" || language == "dotnet") ? ScriptBytes{} : bytes(kValueScripts.at(language));
        if (language == "java") source = java_source("typed", "JavaTypedScript");
        if (language == "dotnet") source = dotnet_source("typed", "DotNetTypedScript");
        check(game.add("typed", make_script_module(source)).has_value() && game.on_engine_initialized(engine).has_value(), language + ": the typed script starts");
        auto *host = ScriptHost::find(engine);
        if (host == nullptr) return;
        using Foundation::Value;
        Value request = Value::map();
        request.set("n", 7).set("name", "enemy").set("raw", Foundation::ValueBytes{{0x00, 0xFF}});
        auto reply = call_value(*host, "typed", "reflect", request);
        check(reply.has_value(), language + ": a typed call round-trips" + (reply ? "" : " (" + message_of(reply.error()) + ")"));
        if (reply) {
            check(reply->find("n") && reply->find("n")->as_int() && *reply->find("n")->as_int() == 7, language + ": an integer survives");
            check(reply->find("name") && reply->find("name")->as_string() && *reply->find("name")->as_string() == "enemy", language + ": a string survives");
            check(reply->find("raw") && reply->find("raw")->as_bytes() && reply->find("raw")->as_bytes()->data.size() == 2, language + ": bytes survive");
            check(reply->find("seen_by") && reply->find("seen_by")->as_string() && *reply->find("seen_by")->as_string() == std::string{language == "lua" ? "lua" : language == "java" ? "java" : language == "dotnet" ? "dotnet" : "js"}, language + ": the script added a field");
            const Value *items = reply->find("items");
            check(items && items->as_array() && items->as_array()->size() == 3 && (*items->as_array())[0].as_int() && (*items->as_array())[1].as_float() && *(*items->as_array())[1].as_float() == 2.5,
                  language + ": an array mixes integers and floats");
            check(reply->find("empty") && reply->find("empty")->as_array() && reply->find("empty")->as_array()->empty(), language + ": an empty array stays an array");
            check(reply->find("nothing") && reply->find("nothing")->is_nil(), language + ": nil is kept as nil");
            if (language == "javascript") check(reply->find("big") && reply->find("big")->as_int() && *reply->find("big")->as_int() == 9007199254740993LL, language + ": a BigInt keeps all 64 bits");
        }
        auto bad = host->call("typed", "bad", bytes("x"));
        check(bad && text(*bad) != "accepted" && !text(*bad).empty(), language + ": decoding garbage reports why instead of returning a value");
        game.on_shutdown(engine);
    }

    std::string packed(Ecs::Entity entity) { return std::to_string(static_cast<std::uint64_t>(entity.index) | (static_cast<std::uint64_t>(entity.generation) << 32)); }

    void exercise_entities(const std::string &language) {
        EngineT engine;
        CompositeGameLogic game;
        ScriptSource source;
        source.name = "behaviour";
        source.language = language;
        source.code = (language == "java" || language == "dotnet") ? ScriptBytes{} : bytes(kEntityScripts.at(language));
        if (language == "java") source = java_source("behaviour", "JavaEntityScript");
        if (language == "dotnet") source = dotnet_source("behaviour", "DotNetEntityScript");
        check(game.add("behaviour", make_script_module(source)).has_value() && game.on_engine_initialized(engine).has_value(), language + ": the behaviour script starts");
        auto *host = ScriptHost::find(engine);
        if (host == nullptr) return;
        auto &world = engine.ecs_world();
        const Ecs::Entity a = world.spawn(EntityMarker{});
        const Ecs::Entity b = world.spawn(EntityMarker{});
        check(host->attach(engine, "behaviour", a, bytes("sword")).has_value(), language + ": attach an entity");
        auto refused = host->attach(engine, "behaviour", b, bytes("refuse"));
        check(!refused && message_of(refused.error()).find("refuses") != std::string::npos, language + ": the script refuses an entity with its own message");
        check(host->attached("behaviour").size() == 1, language + ": a refused entity is not attached");
        engine.update(0.016);
        world.destroy(a);
        engine.update(0.016);
        auto events = host->call("behaviour", "log", {});
        const std::string expected_a = packed(a);
        check(events && text(*events).find("attach " + expected_a + " sword;") != std::string::npos, language + ": attach got the packed entity and its arguments (got '" + (events ? text(*events) : "error") + "')");
        check(events && text(*events).find("update " + expected_a + " 1;") != std::string::npos, language + ": update_entity ran");
        check(events && text(*events).find("detach " + expected_a + ";") != std::string::npos && text(*events).find("update " + expected_a + " 2;") == std::string::npos,
              language + ": a destroyed entity is detached and no longer updated");
        game.on_shutdown(engine);
    }

    void exercise(const std::string &language, const std::vector<std::string> &others) {
        EngineT engine;
        CompositeGameLogic game;
        check(game.add("subject", make_script_module(script(language, "subject", "v1"))).has_value(), language + ": add the script");
        for (const std::string &other : others) {
            check(game.add("peer-" + other, make_script_module(script(other, "peer-" + other, "v1"))).has_value(), language + ": add a peer in " + other);
        }
        const auto started = game.on_engine_initialized(engine);
        check(started.has_value(), language + ": the game starts" + (started ? "" : " (" + message_of(started.error()) + ")"));
        if (!started) return;
        auto *host = ScriptHost::find(engine);
        check(host != nullptr && host->info("subject") && host->info("subject")->language == ustr{language}, language + ": the host reports the language");
        if (host == nullptr) return;

        // update, call, echo of arbitrary bytes
        for (int i = 0; i < 3; ++i) engine.update(0.016);
        auto count = host->call("subject", "count", {});
        check(count && text(*count) == "3", language + ": update ran three times");
        auto echoed = host->call("subject", "echo", bytes("hello \xc3\xa9"));
        check(echoed && text(*echoed) == "hello \xc3\xa9", language + ": a call returns what it was given (UTF-8 intact)");

        // a host function the application registered
        ScriptRegistry::global().add_function("twice", [](std::span<const std::byte> args) -> ScriptValue<ScriptBytes> { return bytes(text(args) + text(args)); });
        auto doubled = host->call("subject", "twice", bytes("ab"));
        check(doubled && text(*doubled) == "abab", language + ": a script reaches a host function");

        // an error inside a call comes back as an error carrying the script's own message
        auto failed = host->call("subject", "fail", {});
        check(!failed && message_of(failed.error()).find("kaboom") != std::string::npos, language + ": a failing call reports the script's message");
        check(!host->call("subject", "missing", {}), language + ": an unknown function is an error");

        // messages: between scripts, across languages
        for (const std::string &other : others) {
            auto sent = host->call("subject", "ping", bytes("peer-" + other));
            check(sent.has_value(), language + ": send to " + other);
            engine.update(0.016);
            auto seen = host->call("peer-" + other, "last", {});
            check(seen && text(*seen) == "subject:hello=world", language + " -> " + other + ": the message arrived (got '" + (seen ? text(*seen) : "error") + "')");
        }
        auto from_peers = host->call("subject", "last", {});
        check(from_peers.has_value(), language + ": last");

        // hot reload hands the state over
        bool reloaded = false;
        host->request_reload(engine, script(language, "subject", "v2"), [&](GameLogicResult r) { reloaded = r.has_value(); });
        engine.update(0.016);
        check(reloaded, language + ": the reload succeeded");
        auto version = host->call("subject", "version", {});
        check(version && text(*version) == "v2" && host->info("subject")->generation == 2,
              language + ": the new version answers (version '" + (version ? text(*version) : "error: " + message_of(version.error())) + "', generation " +
                  std::to_string(host->info("subject") ? host->info("subject")->generation : 0) + ")");
        auto carried = host->call("subject", "count", {});
        check(carried && std::stoi(text(*carried)) >= 4,
              language + ": the tick count survived the reload (count '" + (carried ? text(*carried) : "error: " + message_of(carried.error())) + "')");

        // a reload that does not parse is refused at once and the old one keeps running
        ScriptSource broken = script(language, "subject", "v3");
        broken.code = bytes("this is ( not valid }{ code");
        if (language == "java") broken.options = {{"class", "NoSuchClass"}, {"classpath", STURDY_JAVA_TEST_CLASSES}};
        if (language == "dotnet") broken.options = {{"assembly", STURDY_DOTNET_TEST_ASSEMBLY}, {"class", "NoSuchClass"}};
        bool accepted = true;
        std::string reason;
        host->request_reload(engine, broken, [&](GameLogicResult r) {
            accepted = r.has_value();
            if (!r) reason = message_of(r.error());
        });
        check(!accepted && !reason.empty(), language + ": a script that does not load is refused with a reason (" + reason.substr(0, 60) + ")");
        engine.update(0.016);
        check(host->call("subject", "version", {}).value_or(ScriptBytes{}) == bytes("v2"), language + ": and the running version is untouched");

        // an error in update contains itself: unhealthy, with the message
        (void)host->call("subject", "arm", {});
        engine.update(0.016);
        engine.update(0.016);
        check(host->info("subject") && !host->info("subject")->healthy && host->info("subject")->failure.find("boom in update") != std::string::npos,
              language + ": a throwing update marks the script unhealthy with its message");

        game.on_shutdown(engine);
        check(ScriptHost::find(engine) == nullptr, language + ": shutdown drops the host");
    }

} // namespace

SFT_ECS_COMPONENT(EntityMarker, "test.script_languages.entity_marker");

int main() {
    auto &registry = ScriptRegistry::global();
    const std::vector<std::string> available = ScriptLanguages::available_languages();

    // Nothing is registered until asked for, and asking registers exactly what the build has.
    check(registry.language("lua") == nullptr && registry.language("javascript") == nullptr && registry.language("python") == nullptr, "no language is registered before it is asked for");
    check(ScriptLanguages::register_available(registry) == available.size(), "register_available adds exactly the built languages");
    check(!ScriptLanguages::register_lua(registry), "a language registers once");
    for (const std::string &name : {"lua", "javascript", "python"}) {
        const bool built = std::find(available.begin(), available.end(), name) != available.end();
        check((registry.language(name) != nullptr) == built, std::string("language '") + name + "' is registered iff it was built");
    }
    if (registry.language("lua")) check(registry.language_for_extension(".lua") != nullptr, "Lua is found by extension");
    if (registry.language("javascript")) check(registry.language_for_extension(".js") != nullptr, "JavaScript is found by extension");
    if (registry.language("python")) check(registry.language_for_extension(".py") != nullptr, "Python is found by extension");

    std::string ran;
    for (const std::string &language : available) {
        // Python needs a libpython on the machine; without one it reports that and the test notes it instead of failing the build machine.
        if (language == "dotnet") {
            EngineT engine;
            CompositeGameLogic game;
            (void)game.add("probe", make_script_module(script("dotnet", "probe", "v1")));
            const auto started = game.on_engine_initialized(engine);
            if (!started && message_of(started.error()).find("no .NET runtime") != std::string::npos) {
                std::printf("SKIP dotnet: %s\n", message_of(started.error()).c_str());
                game.on_shutdown(engine);
                continue;
            }
            game.on_shutdown(engine);
        }
        if (language == "java") {
            EngineT engine;
            CompositeGameLogic game;
            (void)game.add("probe", make_script_module(script("java", "probe", "v1")));
            const auto started = game.on_engine_initialized(engine);
            if (!started && message_of(started.error()).find("no Java runtime") != std::string::npos) {
                std::printf("SKIP java: %s\n", message_of(started.error()).c_str());
                game.on_shutdown(engine);
                continue;
            }
            game.on_shutdown(engine);
        }
        if (language == "python") {
            EngineT engine;
            CompositeGameLogic game;
            (void)game.add("probe", make_script_module(script("python", "probe", "v1")));
            const auto started = game.on_engine_initialized(engine);
            if (!started && message_of(started.error()).find("no Python 3 library") != std::string::npos) {
                std::printf("SKIP python: %s\n", message_of(started.error()).c_str());
                game.on_shutdown(engine);
                continue;
            }
            game.on_shutdown(engine);
        }
        std::vector<std::string> peers;
        for (const std::string &other : available) {
            if (other != language) peers.push_back(other);
        }
        exercise(language, peers);
        exercise_entities(language);
        if (kValueScripts.contains(language) || language == "java" || language == "dotnet") exercise_values(language);
        ran += (ran.empty() ? "" : ", ") + language;
    }
    std::printf("languages exercised: %s\n", ran.empty() ? "(none built)" : ran.c_str());
    return failures == 0 ? 0 : 1;
}
