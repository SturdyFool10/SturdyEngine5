#pragma once

// Script languages for the engine's script system (Engine/Script.hpp): Lua, JavaScript and Python, each one optional and each paid for only by the
// program that uses it.
//
//  * Built only when asked: STURDY_SCRIPT_LUA, STURDY_SCRIPT_JAVASCRIPT and STURDY_SCRIPT_PYTHON (CMake options). A language that is not built
//    costs nothing, and `available_languages()` says which are.
//  * Linked only when registered: each language lives in its own translation unit behind its own `register_*` function, so a program that never
//    names `register_lua` does not carry Lua (the static archive contributes only what is referenced). `register_available` registers every
//    language the build has, for programs that want them all.
//  * Started only when used: registering a language creates a small object; its interpreter is created when the first script in that
//    language loads, and torn down with that script. Python's runtime (libpython) is not even linked: it is opened with dlopen at that moment.
//
// Every language gives a script the same shape (see plans/scripting-languages.md): global functions `start()`, `update(dt, elapsed, tick)`, `stop()`,
// `on_message(from, topic, payload)`, `save_state()` / `restore_state(state)` and any number of functions callable by name; and the same `host`
// object: `host.name`, `host.log(level, text)`, `host.call(function, payload)`, `host.send(script, topic, payload)`,
// `host.publish(topic, payload)`, `host.subscribe(topic)` and `host.unsubscribe(topic)`. Payloads are byte strings (a Lua string, a Python
// `bytes`, a UTF-8 JavaScript string).
//
// C++ and Rust scripts are native modules (`make_native_script_module`, `sturdy-script`), Java and C# through the generated C ABI bindings
// (FFI/bindings): they need no adapter here.

#include <Engine/Script.hpp>

#include <string>
#include <vector>

namespace SFT::ScriptLanguages {

    /// The languages this build contains ("lua", "javascript", "python").
    [[nodiscard]] std::vector<std::string> available_languages();

    /// Registers Lua (extension .lua). Returns false if this build has no Lua or one is already registered.
    bool register_lua(Engine::ScriptRegistry &registry = Engine::ScriptRegistry::global());

    /// Registers JavaScript (QuickJS; extensions .js and .mjs).
    bool register_javascript(Engine::ScriptRegistry &registry = Engine::ScriptRegistry::global());

    /// Registers Python (extension .py). Needs a Python 3 shared library on the machine when a script loads; none is linked.
    bool register_python(Engine::ScriptRegistry &registry = Engine::ScriptRegistry::global());
    /// Java: `libjvm` is opened at run time when the first Java script loads (`$JAVA_HOME` or `$STURDY_JAVA_LIBRARY`); the script is a class implementing
    /// `dev.sturdy.script.Script`, named by the `class` load option and found on the `classpath` option (or the source's path). Built only with STURDY_SCRIPT_JAVA.
    bool register_java(Engine::ScriptRegistry &registry = Engine::ScriptRegistry::global());
    /// .NET: `hostfxr` is opened at run time when the first .NET script loads (`$DOTNET_ROOT`); the script is a class implementing `Sturdy.Script.IScript` in an
    /// assembly given by the `assembly` option (or the source's path), the class by the `class` option. Built only with STURDY_SCRIPT_DOTNET.
    bool register_dotnet(Engine::ScriptRegistry &registry = Engine::ScriptRegistry::global());

    /// Registers every language this build has; returns how many were added.
    std::size_t register_available(Engine::ScriptRegistry &registry = Engine::ScriptRegistry::global());

} // namespace SFT::ScriptLanguages
