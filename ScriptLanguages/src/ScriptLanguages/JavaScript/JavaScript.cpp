// JavaScript (QuickJS-ng) as a script language. One runtime and context per script, created when the script loads and freed with it; a program
// that never registers JavaScript never links this file (see ScriptLanguages.hpp). Payloads are UTF-8 strings.

#include <ScriptLanguages/ScriptLanguages.hpp>
#include <ScriptLanguages/Support.hpp>

extern "C" {
#include <quickjs.h>
}

#include <Foundation/Value.hpp>

#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace SFT::ScriptLanguages {

    namespace {

        using namespace Support;

        Context *context_of(JSContext *ctx) { return static_cast<Context *>(JS_GetContextOpaque(ctx)); }

        /// A JavaScript string argument as UTF-8 (empty for a missing or non-string argument that cannot be converted).
        std::string text_arg(JSContext *ctx, int argc, JSValueConst *argv, int index) {
            if (index >= argc) return {};
            std::size_t length = 0;
            const char *data = JS_ToCStringLen(ctx, &length, argv[index]);
            if (data == nullptr) return {};
            std::string out(data, length);
            JS_FreeCString(ctx, data);
            return out;
        }

        std::span<const std::byte> as_span(const std::string &text) { return {reinterpret_cast<const std::byte *>(text.data()), text.size()}; }

        /// Bytes of an ArrayBuffer or typed array (a view's own window of its buffer); false when `value` is neither.
        bool buffer_bytes(JSContext *ctx, JSValueConst value, std::string &out) {
            std::size_t size = 0;
            if (JS_IsArrayBuffer(value)) {
                if (const std::uint8_t *data = JS_GetArrayBuffer(ctx, &size, value)) {
                    out.assign(reinterpret_cast<const char *>(data), size);
                    return true;
                }
                return false;
            }
            std::size_t offset = 0, length = 0, element = 0;
            JSValue buffer = JS_GetTypedArrayBuffer(ctx, value, &offset, &length, &element);
            if (JS_IsException(buffer)) {
                JSValue ignored = JS_GetException(ctx);
                JS_FreeValue(ctx, ignored);
                return false;
            }
            const std::uint8_t *data = JS_GetArrayBuffer(ctx, &size, buffer);
            const bool ok = data != nullptr && offset + length <= size;
            if (ok) out.assign(reinterpret_cast<const char *>(data) + offset, length);
            JS_FreeValue(ctx, buffer);
            return ok;
        }

        /// A payload argument: a string (UTF-8) or an ArrayBuffer / typed array (raw bytes, which is how an encoded Value travels).
        std::string payload_arg(JSContext *ctx, int argc, JSValueConst *argv, int index) {
            std::string bytes;
            if (index < argc && buffer_bytes(ctx, argv[index], bytes)) return bytes;
            return text_arg(ctx, argc, argv, index);
        }

        /// A payload as the script sees it: an encoded Value arrives as an ArrayBuffer (strings cannot carry arbitrary bytes), anything else as a string.
        JSValue payload_value(JSContext *ctx, std::span<const std::byte> bytes) {
            if (!bytes.empty() && static_cast<std::uint8_t>(bytes[0]) == Foundation::Value::magic[0]) {
                return JS_NewArrayBufferCopy(ctx, reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
            }
            return JS_NewStringLen(ctx, reinterpret_cast<const char *>(bytes.data()), bytes.size());
        }

        // ---- the universal Value (Foundation/Value.hpp) as JavaScript values: `value.encode(x)` -> ArrayBuffer, `value.decode(buffer)` ----
        // null/undefined <-> nil, boolean, number (an integral number within +-2^53 is an integer, anything else a float; a BigInt is an integer), string,
        // ArrayBuffer / typed array <-> bytes, Array <-> array, plain object <-> map. Encoded Values reach a script as ArrayBuffers and are returned as one.
        std::optional<Foundation::Value> from_js(JSContext *ctx, JSValueConst v, int depth, std::string &problem) {
            if (depth > static_cast<int>(Foundation::Value::max_depth)) {
                problem = "value is nested deeper than 64";
                return std::nullopt;
            }
            if (JS_IsNull(v) || JS_IsUndefined(v)) return Foundation::Value{};
            if (JS_IsBool(v)) return Foundation::Value{JS_ToBool(ctx, v) != 0};
            if (JS_IsBigInt(v)) {
                std::int64_t big = 0;
                if (JS_ToBigInt64(ctx, &big, v) != 0) {
                    problem = "a BigInt does not fit 64 bits";
                    JSValue ignored = JS_GetException(ctx);
                    JS_FreeValue(ctx, ignored);
                    return std::nullopt;
                }
                return Foundation::Value{static_cast<long long>(big)};
            }
            if (JS_IsNumber(v)) {
                double number = 0;
                JS_ToFloat64(ctx, &number, v);
                if (std::isfinite(number) && number == std::floor(number) && std::fabs(number) <= 9007199254740992.0 && !(number == 0 && std::signbit(number))) {
                    return Foundation::Value{static_cast<long long>(number)};
                }
                return Foundation::Value{number};
            }
            if (JS_IsString(v)) {
                std::size_t length = 0;
                const char *data = JS_ToCStringLen(ctx, &length, v);
                if (data == nullptr) {
                    problem = "cannot read a string";
                    return std::nullopt;
                }
                Foundation::Value out{std::string{data, length}};
                JS_FreeCString(ctx, data);
                return out;
            }
            std::string bytes;
            if (buffer_bytes(ctx, v, bytes)) {
                return Foundation::Value{Foundation::ValueBytes{std::vector<Foundation::u8>(bytes.begin(), bytes.end())}};
            }
            if (JS_IsArray(v)) {
                JSValue length_value = JS_GetPropertyStr(ctx, v, "length");
                std::uint32_t length = 0;
                JS_ToUint32(ctx, &length, length_value);
                JS_FreeValue(ctx, length_value);
                Foundation::Value out = Foundation::Value::array();
                for (std::uint32_t i = 0; i < length; ++i) {
                    JSValue item_value = JS_GetPropertyUint32(ctx, v, i);
                    auto item = from_js(ctx, item_value, depth + 1, problem);
                    JS_FreeValue(ctx, item_value);
                    if (!item) return std::nullopt;
                    out.push(std::move(*item));
                }
                return out;
            }
            if (JS_IsObject(v) && !JS_IsFunction(ctx, v)) {
                JSPropertyEnum *properties = nullptr;
                std::uint32_t count = 0;
                if (JS_GetOwnPropertyNames(ctx, &properties, &count, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
                    problem = "cannot list an object's properties";
                    return std::nullopt;
                }
                Foundation::Value out = Foundation::Value::map();
                bool ok = true;
                for (std::uint32_t i = 0; i < count && ok; ++i) {
                    const char *key = JS_AtomToCString(ctx, properties[i].atom);
                    JSValue item_value = JS_GetProperty(ctx, v, properties[i].atom);
                    auto item = key != nullptr ? from_js(ctx, item_value, depth + 1, problem) : std::nullopt;
                    JS_FreeValue(ctx, item_value);
                    if (item) out.set(key, std::move(*item));
                    else ok = false;
                    if (key != nullptr) JS_FreeCString(ctx, key);
                }
                for (std::uint32_t i = 0; i < count; ++i) JS_FreeAtom(ctx, properties[i].atom);
                js_free(ctx, properties);
                if (!ok) return std::nullopt;
                return out;
            }
            problem = "cannot encode this JavaScript value (a function or symbol)";
            return std::nullopt;
        }

        JSValue to_js(JSContext *ctx, const Foundation::Value &value) {
            using Foundation::ValueKind;
            switch (value.kind()) {
            case ValueKind::Nil:
                return JS_NULL;
            case ValueKind::Bool:
                return JS_NewBool(ctx, *value.as_bool());
            case ValueKind::Int: {
                const std::int64_t i = *value.as_int();
                return (i >= -9007199254740992LL && i <= 9007199254740992LL) ? JS_NewInt64(ctx, i) : JS_NewBigInt64(ctx, i);
            }
            case ValueKind::Float:
                return JS_NewFloat64(ctx, *value.as_float());
            case ValueKind::String:
                return JS_NewStringLen(ctx, value.as_string()->data(), value.as_string()->size());
            case ValueKind::Bytes:
                return JS_NewArrayBufferCopy(ctx, value.as_bytes()->data.data(), value.as_bytes()->data.size());
            case ValueKind::Array: {
                JSValue array = JS_NewArray(ctx);
                std::uint32_t i = 0;
                for (const Foundation::Value &item : *value.as_array()) JS_SetPropertyUint32(ctx, array, i++, to_js(ctx, item));
                return array;
            }
            case ValueKind::Map: {
                JSValue object = JS_NewObject(ctx);
                for (const auto &[key, item] : *value.as_map()) {
                    JSAtom atom = JS_NewAtomLen(ctx, key.data(), key.size());
                    JS_DefinePropertyValue(ctx, object, atom, to_js(ctx, item), JS_PROP_C_W_E);
                    JS_FreeAtom(ctx, atom);
                }
                return object;
            }
            }
            return JS_UNDEFINED;
        }

        JSValue value_encode(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            std::string problem;
            auto value = from_js(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, 0, problem);
            if (!value) return JS_ThrowTypeError(ctx, "value.encode: %s", problem.c_str());
            auto bytes = value->encode();
            if (!bytes) return JS_ThrowTypeError(ctx, "value.encode: %s", bytes.error().message.c_str());
            return JS_NewArrayBufferCopy(ctx, bytes->data(), bytes->size());
        }

        JSValue value_decode(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            std::string bytes;
            if (argc < 1 || !buffer_bytes(ctx, argv[0], bytes)) return JS_ThrowTypeError(ctx, "value.decode expects an ArrayBuffer or a typed array");
            auto value = Foundation::Value::decode(std::span<const Foundation::u8>{reinterpret_cast<const Foundation::u8 *>(bytes.data()), bytes.size()});
            if (!value) return JS_ThrowTypeError(ctx, "value.decode: %s (at byte %zu)", value.error().message.c_str(), value.error().offset);
            return to_js(ctx, *value);
        }

        JSValue host_log(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            log(*context_of(ctx), text_arg(ctx, argc, argv, 0), text_arg(ctx, argc, argv, 1));
            return JS_UNDEFINED;
        }

        // host.call(function, payload) -> string; throws if the host function fails
        JSValue host_call(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            const std::string function = text_arg(ctx, argc, argv, 0);
            const std::string payload = payload_arg(ctx, argc, argv, 1);
            auto result = call(function, as_span(payload));
            if (!result) return JS_ThrowInternalError(ctx, "%s", message_of(result.error()).c_str());
            return payload_value(ctx, *result);
        }

        JSValue host_send(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            const std::string payload = payload_arg(ctx, argc, argv, 2);
            return JS_NewBool(ctx, send(*context_of(ctx), text_arg(ctx, argc, argv, 0), text_arg(ctx, argc, argv, 1), as_span(payload)));
        }

        JSValue host_publish(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            const std::string payload = payload_arg(ctx, argc, argv, 1);
            return JS_NewInt64(ctx, static_cast<std::int64_t>(publish(*context_of(ctx), text_arg(ctx, argc, argv, 0), as_span(payload))));
        }

        JSValue host_subscribe(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            return JS_NewBool(ctx, subscribe(*context_of(ctx), text_arg(ctx, argc, argv, 0)));
        }

        JSValue host_unsubscribe(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            return JS_NewBool(ctx, unsubscribe(*context_of(ctx), text_arg(ctx, argc, argv, 0)));
        }

        /// The pending exception as text ("message\nstack").
        std::string exception_text(JSContext *ctx) {
            JSValue exception = JS_GetException(ctx);
            std::string text;
            std::size_t length = 0;
            if (const char *message = JS_ToCStringLen(ctx, &length, exception)) {
                text.assign(message, length);
                JS_FreeCString(ctx, message);
            }
            JSValue stack = JS_GetPropertyStr(ctx, exception, "stack");
            if (!JS_IsUndefined(stack)) {
                if (const char *trace = JS_ToCStringLen(ctx, &length, stack)) {
                    if (length != 0) text += "\n" + std::string(trace, length);
                    JS_FreeCString(ctx, trace);
                }
            }
            JS_FreeValue(ctx, stack);
            JS_FreeValue(ctx, exception);
            return text.empty() ? "unknown JavaScript error" : text;
        }

        class JsScript final : public Engine::ScriptInstance {
          public:
            JsScript(std::string name, JSRuntime *runtime, JSContext *context) : runtime_(runtime), ctx_(context) {
                context_.name = std::move(name);
                JS_SetContextOpaque(ctx_, &context_);
            }

            ~JsScript() override {
                JS_FreeContext(ctx_);
                JS_FreeRuntime(runtime_);
            }

            JsScript(const JsScript &) = delete;
            JsScript &operator=(const JsScript &) = delete;

            [[nodiscard]] JSContext *ctx() const noexcept { return ctx_; }
            [[nodiscard]] Context &context() noexcept { return context_; }

            Engine::GameLogicResult start(Engine::Engine &engine) override {
                context_.engine = &engine;
                std::string failure;
                if (!invoke("start", {}, nullptr, failure)) return std::unexpected(Support::error(failure));
                return {};
            }

            void update(Engine::Engine &, const Engine::ScriptTick &tick) override {
                if (!has_function("update")) return;
                JSValue arguments[3] = {JS_NewFloat64(ctx_, tick.delta_seconds), JS_NewFloat64(ctx_, tick.elapsed_seconds),
                                        JS_NewInt64(ctx_, static_cast<std::int64_t>(tick.tick))};
                std::string failure;
                const bool ok = invoke("update", {arguments, 3}, nullptr, failure);
                for (JSValue &value : arguments) JS_FreeValue(ctx_, value);
                if (!ok) throw std::runtime_error(failure);
            }

            void stop(Engine::Engine &) noexcept override {
                std::string failure;
                try {
                    (void)invoke("stop", {}, nullptr, failure);
                } catch (...) {
                }
                if (!failure.empty()) Foundation::log_warn("[script {}] stop failed: {}", context_.name, failure);
                context_.engine = nullptr;
            }

            std::optional<Engine::ScriptBytes> save_state() override {
                if (!has_function("save_state")) return std::nullopt;
                Engine::ScriptBytes out;
                std::string failure;
                if (!invoke("save_state", {}, &out, failure)) {
                    Foundation::log_warn("[script {}] save_state failed: {}", context_.name, failure);
                    return std::nullopt;
                }
                return out;
            }

            bool restore_state(std::span<const std::byte> state) override {
                if (!has_function("restore_state")) return true;
                JSValue argument = JS_NewStringLen(ctx_, reinterpret_cast<const char *>(state.data()), state.size());
                std::string failure;
                const bool ok = invoke("restore_state", {&argument, 1}, nullptr, failure);
                JS_FreeValue(ctx_, argument);
                if (!ok) Foundation::log_warn("[script {}] restore_state failed: {}", context_.name, failure);
                return ok;
            }

            Engine::ScriptValue<Engine::ScriptBytes> call(std::string_view function, std::span<const std::byte> args) override {
                const std::string name{function};
                if (!has_function(name.c_str())) return std::unexpected(Support::error("no function '" + name + "'"));
                JSValue argument = payload_value(ctx_, args);
                Engine::ScriptBytes out;
                std::string failure;
                const bool ok = invoke(name.c_str(), {&argument, 1}, &out, failure);
                JS_FreeValue(ctx_, argument);
                if (!ok) return std::unexpected(Support::error(failure));
                return out;
            }

            // Per-entity use. The entity is a string of decimal digits (`Support::pack_entity`: a Number cannot hold 64 bits). A script supports entities when it
            // defines `attach` or `update_entity`; `attach(entity, args)` refuses by throwing.
            JSValue entity_value(Ecs::Entity entity) { return JS_NewString(ctx_, std::to_string(Support::pack_entity(entity)).c_str()); }

            Engine::ScriptValue<void> attach(Engine::Engine &, Ecs::Entity entity, std::span<const std::byte> args) override {
                if (!has_function("attach") && !has_function("update_entity")) return Engine::ScriptInstance::attach(*context_.engine, entity, args);
                JSValue arguments[2] = {entity_value(entity), payload_value(ctx_, args)};
                std::string failure;
                const bool ok = invoke("attach", {arguments, 2}, nullptr, failure);
                for (JSValue &value : arguments) JS_FreeValue(ctx_, value);
                if (!ok) return std::unexpected(Support::error(failure));
                return {};
            }

            void detach(Engine::Engine &, Ecs::Entity entity) noexcept override {
                JSValue argument = entity_value(entity);
                std::string failure;
                if (!invoke("detach", {&argument, 1}, nullptr, failure)) Foundation::log_warn("[script {}] detach failed: {}", context_.name, failure);
                JS_FreeValue(ctx_, argument);
            }

            void update_entity(Engine::Engine &, Ecs::Entity entity, const Engine::ScriptTick &tick) override {
                if (!has_function("update_entity")) return;
                JSValue arguments[4] = {entity_value(entity), JS_NewFloat64(ctx_, tick.delta_seconds), JS_NewFloat64(ctx_, tick.elapsed_seconds),
                                        JS_NewInt64(ctx_, static_cast<std::int64_t>(tick.tick))};
                std::string failure;
                const bool ok = invoke("update_entity", {arguments, 4}, nullptr, failure);
                for (JSValue &value : arguments) JS_FreeValue(ctx_, value);
                if (!ok) throw std::runtime_error(failure);
            }

            void on_message(const Engine::ScriptMessage &message) override {
                if (!has_function("on_message")) return;
                JSValue arguments[3] = {JS_NewStringLen(ctx_, message.from.data(), message.from.size()),
                                        JS_NewStringLen(ctx_, message.topic.data(), message.topic.size()),
                                        payload_value(ctx_, message.payload)};
                std::string failure;
                const bool ok = invoke("on_message", {arguments, 3}, nullptr, failure);
                for (JSValue &value : arguments) JS_FreeValue(ctx_, value);
                if (!ok) throw std::runtime_error(failure);
            }

          private:
            bool has_function(const char *name) {
                JSValue global = JS_GetGlobalObject(ctx_);
                JSValue value = JS_GetPropertyStr(ctx_, global, name);
                const bool is_function = JS_IsFunction(ctx_, value);
                JS_FreeValue(ctx_, value);
                JS_FreeValue(ctx_, global);
                return is_function;
            }

            /// Calls the global `name` (a missing optional callback is fine). The result, if wanted, is converted to UTF-8 bytes; undefined/null is empty.
            bool invoke(const char *name, std::span<JSValue> arguments, Engine::ScriptBytes *result, std::string &failure) {
                if (!has_function(name)) return true;
                JSValue global = JS_GetGlobalObject(ctx_);
                JSValue function = JS_GetPropertyStr(ctx_, global, name);
                JSValue value = JS_Call(ctx_, function, global, static_cast<int>(arguments.size()), arguments.data());
                JS_FreeValue(ctx_, function);
                JS_FreeValue(ctx_, global);
                if (JS_IsException(value)) {
                    failure = exception_text(ctx_);
                    return false;
                }
                std::string raw;
                if (result != nullptr && !JS_IsUndefined(value) && !JS_IsNull(value) && buffer_bytes(ctx_, value, raw)) {
                    *result = to_bytes(raw);
                } else if (result != nullptr && !JS_IsUndefined(value) && !JS_IsNull(value)) {
                    std::size_t length = 0;
                    if (const char *data = JS_ToCStringLen(ctx_, &length, value)) {
                        *result = to_bytes(std::string_view{data, length});
                        JS_FreeCString(ctx_, data);
                    }
                }
                JS_FreeValue(ctx_, value);
                return run_jobs(failure);
            }

            /// Promise continuations queued by the call run now, so `async` code makes progress and its failures surface.
            bool run_jobs(std::string &failure) {
                JSContext *job_context = nullptr;
                for (;;) {
                    const int status = JS_ExecutePendingJob(runtime_, &job_context);
                    if (status == 0) return true;
                    if (status < 0) {
                        failure = exception_text(job_context != nullptr ? job_context : ctx_);
                        return false;
                    }
                }
            }

            JSRuntime *runtime_ = nullptr;
            JSContext *ctx_ = nullptr;
            Context context_;
        };

        class JavaScriptLanguage final : public Engine::ScriptLanguage {
          public:
            [[nodiscard]] std::string name() const override { return "javascript"; }
            [[nodiscard]] std::vector<std::string> extensions() const override { return {".js", ".mjs"}; }

            [[nodiscard]] Engine::ScriptValue<std::unique_ptr<Engine::ScriptInstance>> load(const Engine::ScriptSource &source) override {
                JSRuntime *runtime = JS_NewRuntime();
                if (runtime == nullptr) return std::unexpected(Support::error("could not create a JavaScript runtime"));
                JSContext *ctx = JS_NewContext(runtime);
                if (ctx == nullptr) {
                    JS_FreeRuntime(runtime);
                    return std::unexpected(Support::error("could not create a JavaScript context"));
                }
                auto script = std::make_unique<JsScript>(source.name, runtime, ctx);

                JSValue global = JS_GetGlobalObject(ctx);
                JSValue host = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, host, "name", JS_NewStringLen(ctx, source.name.data(), source.name.size()));
                JS_SetPropertyStr(ctx, host, "log", JS_NewCFunction(ctx, host_log, "log", 2));
                JS_SetPropertyStr(ctx, host, "call", JS_NewCFunction(ctx, host_call, "call", 2));
                JS_SetPropertyStr(ctx, host, "send", JS_NewCFunction(ctx, host_send, "send", 3));
                JS_SetPropertyStr(ctx, host, "publish", JS_NewCFunction(ctx, host_publish, "publish", 2));
                JS_SetPropertyStr(ctx, host, "subscribe", JS_NewCFunction(ctx, host_subscribe, "subscribe", 1));
                JS_SetPropertyStr(ctx, host, "unsubscribe", JS_NewCFunction(ctx, host_unsubscribe, "unsubscribe", 1));
                JS_SetPropertyStr(ctx, global, "host", host);
                JSValue value_object = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, value_object, "encode", JS_NewCFunction(ctx, value_encode, "encode", 1));
                JS_SetPropertyStr(ctx, value_object, "decode", JS_NewCFunction(ctx, value_decode, "decode", 1));
                JS_SetPropertyStr(ctx, global, "value", value_object);
                JS_FreeValue(ctx, global);

                const std::string filename = source.path.empty() ? source.name : source.path;
                std::string code(reinterpret_cast<const char *>(source.code.data()), source.code.size());
                JSValue result = JS_Eval(ctx, code.c_str(), code.size(), filename.c_str(), JS_EVAL_TYPE_GLOBAL);
                if (JS_IsException(result)) return std::unexpected(Support::error(exception_text(ctx)));
                JS_FreeValue(ctx, result);
                return std::unique_ptr<Engine::ScriptInstance>{std::move(script)};
            }
        };

    } // namespace

    bool register_javascript(Engine::ScriptRegistry &registry) { return registry.add_language(std::make_shared<JavaScriptLanguage>()); }

} // namespace SFT::ScriptLanguages
