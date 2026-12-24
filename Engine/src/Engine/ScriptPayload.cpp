#include <Engine/ScriptPayload.hpp>

#include <Reflection/Json.hpp>

#include <cstring>

namespace SFT::Engine {

    namespace {

        GameLogicError failure(const UString &message) {
            return GameLogicError{UString{message}};
        }

        bool valid_utf8(std::span<const std::byte> bytes) {
            // Reuse the codec's own strictness: a string Value only decodes when it is valid UTF-8.
            std::vector<Foundation::u8> probe(Foundation::Value::magic, Foundation::Value::magic + 4);
            probe.push_back(5);
            for (int i = 0; i < 4; ++i) {
                probe.push_back(static_cast<Foundation::u8>(bytes.size() >> (8 * i)));
            }
            probe.insert(probe.end(), reinterpret_cast<const Foundation::u8 *>(bytes.data()), reinterpret_cast<const Foundation::u8 *>(bytes.data()) + bytes.size());
            return Foundation::Value::decode(probe).has_value();
        }

        std::span<const Foundation::u8> as_u8(std::span<const std::byte> bytes) {
            return {reinterpret_cast<const Foundation::u8 *>(bytes.data()), bytes.size()};
        }

    } // namespace

    ScriptValue<Foundation::Value> payload_to_value(std::span<const std::byte> payload) {
        if (payload.empty()) {
            return Foundation::Value{};
        }
        if (Foundation::Value::looks_encoded(as_u8(payload))) {
            auto decoded = Foundation::Value::decode(as_u8(payload));
            if (!decoded) {
                return std::unexpected(failure("payload is not a valid Value: " + decoded.error().message + " (at byte " + std::to_string(decoded.error().offset) + ")"));
            }
            return std::move(*decoded);
        }
        if (valid_utf8(payload)) {
            return Foundation::Value{std::string{reinterpret_cast<const char *>(payload.data()), payload.size()}};
        }
        return Foundation::Value{Foundation::ValueBytes{std::vector<Foundation::u8>(as_u8(payload).begin(), as_u8(payload).end())}};
    }

    ScriptValue<ScriptBytes> value_to_payload(const Foundation::Value &value) {
        auto encoded = value.encode();
        if (!encoded) {
            return std::unexpected(failure("cannot encode the Value: " + encoded.error().message));
        }
        ScriptBytes out(encoded->size());
        if (!encoded->empty()) {
            std::memcpy(out.data(), encoded->data(), encoded->size());
        }
        return out;
    }

    ScriptValue<Foundation::Value> call_value(ScriptHost &host, std::string_view script, std::string_view function, const Foundation::Value &args) {
        auto payload = value_to_payload(args);
        if (!payload) {
            return std::unexpected(payload.error());
        }
        auto reply = host.call(script, function, *payload);
        if (!reply) {
            return std::unexpected(reply.error());
        }
        return payload_to_value(*reply);
    }

    bool send_value(ScriptHost &host, std::string from, std::string to, std::string topic, const Foundation::Value &payload) {
        auto bytes = value_to_payload(payload);
        return bytes && host.send(std::move(from), std::move(to), std::move(topic), std::move(*bytes));
    }

    std::size_t publish_value(ScriptHost &host, std::string from, std::string topic, const Foundation::Value &payload) {
        auto bytes = value_to_payload(payload);
        return bytes ? host.publish(std::move(from), std::move(topic), std::move(*bytes)) : 0;
    }

    bool add_value_function(ScriptRegistry &registry, std::string name, ScriptValueFunction function) {
        return registry.add_function(std::move(name), [function = std::move(function)](std::span<const std::byte> args) -> ScriptValue<ScriptBytes> {
            auto decoded = payload_to_value(args);
            if (!decoded) {
                return std::unexpected(decoded.error());
            }
            auto reply = function(*decoded);
            if (!reply) {
                return std::unexpected(reply.error());
            }
            return value_to_payload(*reply);
        });
    }

    ScriptValue<Foundation::Value> call_value_function(const ScriptRegistry &registry, std::string_view name, const Foundation::Value &args) {
        auto payload = value_to_payload(args);
        if (!payload) {
            return std::unexpected(payload.error());
        }
        auto reply = registry.call_function(name, *payload);
        if (!reply) {
            return std::unexpected(reply.error());
        }
        return payload_to_value(*reply);
    }

    bool value_has_type(const Foundation::Value &value, std::string_view type) noexcept {
        using Foundation::ValueKind;
        if (type == "any" || type.empty()) return true;
        switch (value.kind()) {
        case ValueKind::Nil:
            return type == "nil";
        case ValueKind::Bool:
            return type == "bool";
        case ValueKind::Int:
            return type == "int" || type == "number";
        case ValueKind::Float:
            return type == "float" || type == "number";
        case ValueKind::String:
            return type == "string";
        case ValueKind::Bytes:
            return type == "bytes";
        case ValueKind::Array:
            return type == "array";
        case ValueKind::Map:
            return type == "map";
        }
        return false;
    }

    namespace {
        const char *kind_name(const Foundation::Value &value) {
            using Foundation::ValueKind;
            switch (value.kind()) {
            case ValueKind::Nil: return "nil";
            case ValueKind::Bool: return "bool";
            case ValueKind::Int: return "int";
            case ValueKind::Float: return "float";
            case ValueKind::String: return "string";
            case ValueKind::Bytes: return "bytes";
            case ValueKind::Array: return "array";
            case ValueKind::Map: return "map";
            }
            return "?";
        }
    } // namespace

    ScriptValue<void> validate_arguments(const ScriptSignature &signature, const Foundation::Value &args) {
        if (signature.params.empty()) return {};
        if (!args.as_map()) {
            return std::unexpected(failure(std::string{"arguments must be a map of "} + std::to_string(signature.params.size()) + " named parameter(s), not " + kind_name(args)));
        }
        for (const ScriptParam &param : signature.params) {
            const Foundation::Value *given = args.find(param.name);
            if (given == nullptr) return std::unexpected(failure(std::format("missing argument '{}' ({})", param.name, param.type)));
            if (!value_has_type(*given, param.type)) {
                return std::unexpected(failure(std::format("argument '{}' must be {}, not {}", param.name, param.type, kind_name(*given))));
            }
        }
        return {};
    }

    std::string signature_to_json(const ScriptSignature &signature) {
        using Reflection::Value;
        Value root = Value::make_object();
        root.set("doc", Value{std::string_view{signature.doc}});
        Value params = Value::make_array();
        for (const ScriptParam &param : signature.params) {
            Value item = Value::make_object();
            item.set("name", Value{std::string_view{param.name}});
            item.set("type", Value{std::string_view{param.type}});
            if (!param.doc.empty()) item.set("doc", Value{std::string_view{param.doc}});
            params.push_back(std::move(item));
        }
        root.set("params", std::move(params));
        root.set("returns", Value{std::string_view{signature.returns}});
        return std::string{Reflection::write_json(root).cpp_string_view()};
    }

    ScriptValue<ScriptSignature> signature_from_json(std::string_view json) {
        using Reflection::Value;
        auto parsed = Reflection::parse_json(json);
        if (!parsed) return std::unexpected(failure("signature is not valid JSON: " + std::string{parsed.error().message.cpp_string_view()}));
        if (!parsed->is_object()) return std::unexpected(failure("signature must be a JSON object"));
        static const std::set<std::string, std::less<>> types = {"any", "nil", "bool", "int", "float", "number", "string", "bytes", "array", "map"};
        ScriptSignature out;
        if (const Value *doc = parsed->find("doc")) {
            if (!doc->is_string()) return std::unexpected(failure("\"doc\" must be a string"));
            out.doc = std::string{doc->as_string().cpp_string_view()};
        }
        if (const Value *returns = parsed->find("returns")) {
            if (!returns->is_string() || !types.contains(std::string{returns->as_string().cpp_string_view()})) return std::unexpected(failure("\"returns\" must be one of the value types"));
            out.returns = std::string{returns->as_string().cpp_string_view()};
        }
        if (const Value *params = parsed->find("params")) {
            if (!params->is_array()) return std::unexpected(failure("\"params\" must be an array"));
            for (Foundation::usize i = 0; i < params->size(); ++i) {
                const Value &item = params->at(i);
                const Value *name = item.is_object() ? item.find("name") : nullptr;
                if (name == nullptr || !name->is_string() || name->as_string().cpp_string_view().empty()) return std::unexpected(failure("every parameter needs a non-empty \"name\""));
                ScriptParam param;
                param.name = name->as_string();
                if (const Value *type = item.find("type")) {
                    if (!type->is_string() || !types.contains(std::string{type->as_string().cpp_string_view()})) return std::unexpected(failure(std::format("parameter '{}' has an unknown type", param.name)));
                    param.type = type->as_string();
                }
                if (const Value *doc = item.find("doc"); doc != nullptr && doc->is_string()) param.doc = std::string{doc->as_string().cpp_string_view()};
                out.params.push_back(std::move(param));
            }
        }
        return out;
    }

    bool add_described_function(ScriptRegistry &registry, std::string name, ScriptSignature signature, ScriptValueFunction function) {
        const std::string key = name;
        const ScriptSignature checked = signature;
        const bool added = add_value_function(registry, std::move(name), [checked, function = std::move(function), key](const Foundation::Value &args) -> ScriptValue<Foundation::Value> {
            if (auto valid = validate_arguments(checked, args); !valid) {
                return std::unexpected(failure("calling '" + key + "': " + std::string{std::string_view{valid.error().message}}));
            }
            auto reply = function(args);
            if (reply && !value_has_type(*reply, checked.returns)) {
                return std::unexpected(failure(std::format("'{}' was declared to return {} but returned {}", key, checked.returns, kind_name(*reply))));
            }
            return reply;
        });
        if (added) (void)registry.describe_function(key, std::move(signature));
        return added;
    }

    ScriptValue<std::size_t> emit_signal(ScriptHost &host, const ScriptRegistry &registry, std::string from, const std::string &name, const Foundation::Value &payload) {
        const auto signature = registry.signal_signature(name);
        if (!signature) return std::unexpected(failure("signal '" + name + "' is not declared"));
        if (auto valid = validate_arguments(*signature, payload); !valid) {
            return std::unexpected(failure("signal '" + name + "': " + std::string{std::string_view{valid.error().message}}));
        }
        return publish_value(host, std::move(from), name, payload);
    }

    Foundation::Value describe_registry(const ScriptRegistry &registry) {
        const auto describe = [](const ScriptSignature &signature) {
            Foundation::Value out = Foundation::Value::map();
            out.set("doc", signature.doc.cpp_string());
            Foundation::Value params = Foundation::Value::array();
            for (const ScriptParam &param : signature.params) {
                Foundation::Value item = Foundation::Value::map();
                item.set("name", param.name.cpp_string()).set("type", param.type.cpp_string());
                if (!param.doc.empty()) item.set("doc", param.doc.cpp_string());
                params.push(std::move(item));
            }
            out.set("params", std::move(params)).set("returns", signature.returns.cpp_string());
            return out;
        };
        Foundation::Value functions = Foundation::Value::map();
        for (const std::string &name : registry.function_names()) {
            const auto signature = registry.function_signature(name);
            functions.set(name, signature ? describe(*signature) : Foundation::Value::map());
        }
        Foundation::Value signals = Foundation::Value::map();
        for (const std::string &name : registry.signal_names()) signals.set(name, describe(*registry.signal_signature(name)));
        return Foundation::Value::map().set("functions", std::move(functions)).set("signals", std::move(signals));
    }

} // namespace SFT::Engine
