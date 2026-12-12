// The script languages (Lua, JavaScript, Python), each judged by the same contract: the lifecycle, calls by name, a host function, an error that
// contains itself, messages between scripts (including between scripts of different languages), state handed over by a hot reload, and a load that
// fails with the language's own message. Languages the build does not contain are skipped, and the test says which ran.

#include <ScriptLanguages/ScriptLanguages.hpp>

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

    ScriptSource script(const std::string &language, const std::string &name, const std::string &version) {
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
        check(host != nullptr && host->info("subject") && host->info("subject")->language == language, language + ": the host reports the language");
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
        ran += (ran.empty() ? "" : ", ") + language;
    }
    std::printf("languages exercised: %s\n", ran.empty() ? "(none built)" : ran.c_str());
    return failures == 0 ? 0 : 1;
}
