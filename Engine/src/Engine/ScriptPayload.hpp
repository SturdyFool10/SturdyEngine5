#pragma once

// Typed calls between scripts and modules written in different languages.
//
// Scripts, native modules and host functions exchange byte strings (`ScriptBytes`). This header puts `Foundation::Value` on top of them, so a Lua script can
// call a Rust system with a table and get a table back, a Go plugin can publish an event a Python script reads, and a C++ host function can take numbers and
// strings without any of them inventing an encoding. Nothing here changes the byte-level API: a payload that is not an encoded Value (a plain text string,
// raw binary) is still delivered as it is, and `payload_to_value` shows it to typed code as a string or bytes.
//
//     auto reply = call_value(host, "ai", "choose_target", Value::map().set("origin", Value::array().push(1.0).push(2.0)).set("radius", 30));
//     registry.add_value_function("damage.apply", [](const Value &args) -> ScriptValue<Value> { ... });

#include <Engine/Script.hpp>

#include <Foundation/Value.hpp>

namespace SFT::Engine {

    /// Reads a payload as a Value: an encoded Value decodes (and a malformed one is an error naming what is wrong); anything else is shown as a string when it
    /// is valid UTF-8 and as bytes when it is not; an empty payload is nil.
    [[nodiscard]] ScriptValue<Foundation::Value> payload_to_value(std::span<const std::byte> payload);

    /// The payload bytes for a Value (its wire form).
    [[nodiscard]] ScriptValue<ScriptBytes> value_to_payload(const Foundation::Value &value);

    /// `ScriptHost::call` with a Value for the arguments and the reply.
    [[nodiscard]] ScriptValue<Foundation::Value> call_value(ScriptHost &host, std::string_view script, std::string_view function, const Foundation::Value &args);

    /// `ScriptHost::send` carrying a Value. False when no such script is loaded or the Value cannot be encoded.
    bool send_value(ScriptHost &host, std::string from, std::string to, std::string topic, const Foundation::Value &payload);

    /// `ScriptHost::publish` carrying a Value. Returns how many scripts will get it (0 when the Value cannot be encoded).
    std::size_t publish_value(ScriptHost &host, std::string from, std::string topic, const Foundation::Value &payload);

    /// A host function that takes and returns Values (see `ScriptRegistry::add_function` for the byte-level one). False when the name is taken.
    using ScriptValueFunction = std::function<ScriptValue<Foundation::Value>(const Foundation::Value &args)>;
    bool add_value_function(ScriptRegistry &registry, std::string name, ScriptValueFunction function);

    /// Whether `value` has the type named `type` (any, nil, bool, int, float, number, string, bytes, array, map).
    [[nodiscard]] bool value_has_type(const Foundation::Value &value, std::string_view type) noexcept;

    /// Checks arguments (or a signal payload) against a signature: `args` must be a map (or nil when there are no parameters), every parameter present with its
    /// type. Extra keys are allowed (a newer caller may send more than an older callee reads). The error names the parameter and what was wrong.
    [[nodiscard]] ScriptValue<void> validate_arguments(const ScriptSignature &signature, const Foundation::Value &args);

    /// A signature as JSON, `{"doc": "...", "params": [{"name": "amount", "type": "int", "doc": "..."}], "returns": "map"}`, and back. This is the form the C ABI
    /// takes and returns (`sturdy_script_describe_host_function`), so a function written in any language can describe itself.
    [[nodiscard]] std::string signature_to_json(const ScriptSignature &signature);
    [[nodiscard]] ScriptValue<ScriptSignature> signature_from_json(std::string_view json);

    /// `add_value_function` with a signature: the arguments are validated before the function runs and its reply after (an invalid call never reaches the
    /// function, and a function returning the wrong type is reported as a bug in it). Registers the signature so it can be listed.
    bool add_described_function(ScriptRegistry &registry, std::string name, ScriptSignature signature, ScriptValueFunction function);

    /// Sends `payload` to every script subscribed to the signal `name`, after checking it against the signal's declared signature. An undeclared signal is an
    /// error (declare it with `ScriptRegistry::declare_signal`); returns how many scripts will get it.
    [[nodiscard]] ScriptValue<std::size_t> emit_signal(ScriptHost &host, const ScriptRegistry &registry, std::string from, const std::string &name, const Foundation::Value &payload);

    /// Everything the registry knows as one Value (`{"functions": {name: signature, ...}, "signals": {...}}`), for an editor, a debug console or a script that
    /// wants to discover what it can call.
    [[nodiscard]] Foundation::Value describe_registry(const ScriptRegistry &registry);

    /// `ScriptRegistry::call_function` with Values.
    [[nodiscard]] ScriptValue<Foundation::Value> call_value_function(const ScriptRegistry &registry, std::string_view name, const Foundation::Value &args);

} // namespace SFT::Engine
