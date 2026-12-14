#pragma once

// What every language adapter needs and none of them should write twice: byte/string conversion, errors, and the host functions behind the
// `host` object (log, call, send, publish, subscribe).

#include <Engine/Script.hpp>
#include <Foundation/Foundation.hpp>

#include <cstring>
#include <string>
#include <string_view>

namespace SFT::ScriptLanguages::Support {

    [[nodiscard]] inline Engine::ScriptBytes to_bytes(std::string_view text) {
        Engine::ScriptBytes out(text.size());
        if (!text.empty()) std::memcpy(out.data(), text.data(), text.size());
        return out;
    }

    [[nodiscard]] inline std::string to_string(std::span<const std::byte> data) {
        return std::string(reinterpret_cast<const char *>(data.data()), data.size());
    }

    [[nodiscard]] inline Engine::GameLogicError error(std::string message) { return Engine::GameLogicError{UString{std::move(message)}}; }

    [[nodiscard]] inline std::string message_of(const Engine::GameLogicError &failure) { return std::string(std::string_view{failure.message}); }

    /// The part of a running script the host functions need: who it is, and the engine it runs in (set at `start`, null before).
    struct Context {
        std::string name;
        Engine::Engine *engine = nullptr;
    };

    /// How an entity reaches an interpreted script: one 64-bit integer, `index | generation << 32` (a Lua integer, a Python int, a JavaScript BigInt-free Number
    /// would lose bits, so JavaScript gets it as a string of decimal digits). Zero is never a live entity.
    [[nodiscard]] inline std::uint64_t pack_entity(Ecs::Entity entity) noexcept { return static_cast<std::uint64_t>(entity.index) | (static_cast<std::uint64_t>(entity.generation) << 32); }
    [[nodiscard]] inline Ecs::Entity unpack_entity(std::uint64_t packed) noexcept {
        return Ecs::Entity{.index = static_cast<std::uint32_t>(packed & 0xFFFFFFFFu), .generation = static_cast<std::uint32_t>(packed >> 32)};
    }

    /// `host.log(level, text)`: level is "trace", "debug", "info", "warn" or "error" (anything else is info).
    inline void log(const Context &context, std::string_view level, const std::string &text) {
        if (level == "error") Foundation::log_error("[script {}] {}", context.name, text);
        else if (level == "warn" || level == "warning") Foundation::log_warn("[script {}] {}", context.name, text);
        else Foundation::log_info("[script {}] {}", context.name, text);
    }

    /// `host.call(function, payload)`: a function the application registered with `ScriptRegistry::add_function`.
    [[nodiscard]] inline Engine::ScriptValue<Engine::ScriptBytes> call(std::string_view function, std::span<const std::byte> payload) {
        return Engine::ScriptRegistry::global().call_function(function, payload);
    }

    /// `host.send(script, topic, payload)`: false if the engine is not running yet or the script does not exist.
    inline bool send(const Context &context, std::string_view script, std::string_view topic, std::span<const std::byte> payload) {
        if (context.engine == nullptr) return false;
        return Engine::ScriptHost::of(*context.engine).send(context.name, std::string(script), std::string(topic), Engine::ScriptBytes(payload.begin(), payload.end()));
    }

    /// `host.publish(topic, payload)`: how many scripts will receive it.
    inline std::size_t publish(const Context &context, std::string_view topic, std::span<const std::byte> payload) {
        if (context.engine == nullptr) return 0;
        return Engine::ScriptHost::of(*context.engine).publish(context.name, std::string(topic), Engine::ScriptBytes(payload.begin(), payload.end()));
    }

    inline bool subscribe(const Context &context, std::string_view topic) {
        return context.engine != nullptr && Engine::ScriptHost::of(*context.engine).subscribe(context.name, std::string(topic));
    }

    inline bool unsubscribe(const Context &context, std::string_view topic) {
        return context.engine != nullptr && Engine::ScriptHost::of(*context.engine).unsubscribe(context.name, topic);
    }

} // namespace SFT::ScriptLanguages::Support
