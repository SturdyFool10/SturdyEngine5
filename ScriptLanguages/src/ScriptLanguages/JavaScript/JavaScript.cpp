// JavaScript (QuickJS-ng) as a script language. One runtime and context per script, created when the script loads and freed with it; a program
// that never registers JavaScript never links this file (see ScriptLanguages.hpp). Payloads are UTF-8 strings.

#include <ScriptLanguages/ScriptLanguages.hpp>
#include <ScriptLanguages/Support.hpp>

extern "C" {
#include <quickjs.h>
}

#include <stdexcept>
#include <string>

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

        JSValue host_log(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            log(*context_of(ctx), text_arg(ctx, argc, argv, 0), text_arg(ctx, argc, argv, 1));
            return JS_UNDEFINED;
        }

        // host.call(function, payload) -> string; throws if the host function fails
        JSValue host_call(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            const std::string function = text_arg(ctx, argc, argv, 0);
            const std::string payload = text_arg(ctx, argc, argv, 1);
            auto result = call(function, as_span(payload));
            if (!result) return JS_ThrowInternalError(ctx, "%s", message_of(result.error()).c_str());
            return JS_NewStringLen(ctx, reinterpret_cast<const char *>(result->data()), result->size());
        }

        JSValue host_send(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            const std::string payload = text_arg(ctx, argc, argv, 2);
            return JS_NewBool(ctx, send(*context_of(ctx), text_arg(ctx, argc, argv, 0), text_arg(ctx, argc, argv, 1), as_span(payload)));
        }

        JSValue host_publish(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
            const std::string payload = text_arg(ctx, argc, argv, 1);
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
                JSValue argument = JS_NewStringLen(ctx_, reinterpret_cast<const char *>(args.data()), args.size());
                Engine::ScriptBytes out;
                std::string failure;
                const bool ok = invoke(name.c_str(), {&argument, 1}, &out, failure);
                JS_FreeValue(ctx_, argument);
                if (!ok) return std::unexpected(Support::error(failure));
                return out;
            }

            void on_message(const Engine::ScriptMessage &message) override {
                if (!has_function("on_message")) return;
                JSValue arguments[3] = {JS_NewStringLen(ctx_, message.from.data(), message.from.size()),
                                        JS_NewStringLen(ctx_, message.topic.data(), message.topic.size()),
                                        JS_NewStringLen(ctx_, reinterpret_cast<const char *>(message.payload.data()), message.payload.size())};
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
                if (result != nullptr && !JS_IsUndefined(value) && !JS_IsNull(value)) {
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
