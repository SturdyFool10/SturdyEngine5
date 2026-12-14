// Java as a script language. The JVM is not linked: `libjvm` is opened at run time, the first time a Java script loads (the way libpython is for Python
// scripts), and kept for the life of the process (a JVM cannot be created twice). A program that never registers Java never links this file.
//
// A script is a class implementing `dev.sturdy.script.Script` (Java/dev/sturdy/script/Script.java). Its `class` option names it and its `classpath` option (or the
// script's path) says where its classes are; each load gets a class loader of its own, so a hot reload loads the new classes. The engine's own Java classes
// (`dev.sturdy.script.*`) are found on the JVM's class path, which comes from `$STURDY_JAVA_RUNTIME` or the directory this build compiled them into.

#include <ScriptLanguages/ScriptLanguages.hpp>
#include <ScriptLanguages/Support.hpp>

#include <jni.h>

#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifndef STURDY_JAVA_RUNTIME_CLASSES
#define STURDY_JAVA_RUNTIME_CLASSES ""
#endif
#ifndef STURDY_JAVA_HOME
#define STURDY_JAVA_HOME ""
#endif

namespace SFT::ScriptLanguages {

    namespace {

        using namespace Support;

        // ---------------------------------------------------------------------------------------------------------------------------------
        // The JVM
        // ---------------------------------------------------------------------------------------------------------------------------------
        struct Jvm {
            JavaVM *vm = nullptr;
            jclass runner = nullptr;
            jmethodID create = nullptr, start = nullptr, update = nullptr, stop = nullptr, call = nullptr, on_message = nullptr, save_state = nullptr,
                      restore_state = nullptr, attach = nullptr, detach = nullptr, update_entity = nullptr, supports_entities = nullptr, close = nullptr, describe = nullptr;
            jfieldID host_context = nullptr;
        };

        Jvm g_jvm;
        std::string g_jvm_error;
        std::once_flag g_jvm_once;

        std::vector<std::filesystem::path> jvm_candidates() {
            std::vector<std::filesystem::path> out;
            const auto add_home = [&](const std::string &home) {
                if (home.empty()) return;
                out.push_back(std::filesystem::path{home} / "lib" / "server" / "libjvm.so");
                out.push_back(std::filesystem::path{home} / "lib" / "server" / "libjvm.dylib");
                out.push_back(std::filesystem::path{home} / "bin" / "server" / "jvm.dll");
                out.push_back(std::filesystem::path{home} / "jre" / "lib" / "amd64" / "server" / "libjvm.so");
            };
            if (const char *library = std::getenv("STURDY_JAVA_LIBRARY")) out.emplace_back(library);
            if (const char *home = std::getenv("JAVA_HOME")) add_home(home);
            add_home(STURDY_JAVA_HOME);
            add_home("/usr/lib/jvm/default");
            return out;
        }

        void *open_library(const std::filesystem::path &path) {
#if defined(_WIN32)
            return reinterpret_cast<void *>(LoadLibraryW(path.c_str()));
#else
            return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        }
        void *find_symbol(void *library, const char *name) {
#if defined(_WIN32)
            return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
            return dlsym(library, name);
#endif
        }

        JNIEnv *current_env() {
            JNIEnv *env = nullptr;
            if (g_jvm.vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_10) == JNI_OK) return env;
            // An engine thread seen for the first time: attach it (as a daemon, so it never keeps the JVM from exiting) and leave it attached.
            if (g_jvm.vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void **>(&env), nullptr) != JNI_OK) return nullptr;
            return env;
        }

        Context *host_context_of(JNIEnv *env, jobject host) { return reinterpret_cast<Context *>(env->GetLongField(host, g_jvm.host_context)); }

        std::string utf(JNIEnv *env, jstring text) {
            if (text == nullptr) return {};
            const char *chars = env->GetStringUTFChars(text, nullptr);
            std::string out = chars != nullptr ? chars : "";
            if (chars != nullptr) env->ReleaseStringUTFChars(text, chars);
            return out;
        }

        std::string byte_array(JNIEnv *env, jbyteArray array) {
            if (array == nullptr) return {};
            const jsize length = env->GetArrayLength(array);
            std::string out(static_cast<std::size_t>(length), '\0');
            if (length > 0) env->GetByteArrayRegion(array, 0, length, reinterpret_cast<jbyte *>(out.data()));
            return out;
        }

        jbyteArray to_java_bytes(JNIEnv *env, std::span<const std::byte> bytes) {
            jbyteArray array = env->NewByteArray(static_cast<jsize>(bytes.size()));
            if (array != nullptr && !bytes.empty()) env->SetByteArrayRegion(array, 0, static_cast<jsize>(bytes.size()), reinterpret_cast<const jbyte *>(bytes.data()));
            return array;
        }

        std::span<const std::byte> as_span(const std::string &text) { return {reinterpret_cast<const std::byte *>(text.data()), text.size()}; }

        /// The pending Java exception as text with its stack (and cleared); empty when none is pending.
        std::string take_exception(JNIEnv *env) {
            if (!env->ExceptionCheck()) return {};
            jthrowable exception = env->ExceptionOccurred();
            env->ExceptionClear();
            std::string text = "a Java exception was thrown";
            if (g_jvm.describe != nullptr && exception != nullptr) {
                auto described = static_cast<jstring>(env->CallStaticObjectMethod(g_jvm.runner, g_jvm.describe, exception));
                if (env->ExceptionCheck()) env->ExceptionClear();
                else if (described != nullptr) text = utf(env, described);
            }
            return text;
        }

        // The natives behind dev.sturdy.script.Host
        void JNICALL host_log(JNIEnv *env, jobject self, jstring level, jstring text) { log(*host_context_of(env, self), utf(env, level), utf(env, text)); }

        jbyteArray JNICALL host_call(JNIEnv *env, jobject, jstring function, jbyteArray payload) {
            const std::string input = byte_array(env, payload);
            auto result = call(utf(env, function), as_span(input));
            if (!result) {
                env->ThrowNew(env->FindClass("java/lang/RuntimeException"), message_of(result.error()).c_str());
                return nullptr;
            }
            return to_java_bytes(env, *result);
        }

        jboolean JNICALL host_send(JNIEnv *env, jobject self, jstring script, jstring topic, jbyteArray payload) {
            const std::string input = byte_array(env, payload);
            return send(*host_context_of(env, self), utf(env, script), utf(env, topic), as_span(input)) ? JNI_TRUE : JNI_FALSE;
        }

        jlong JNICALL host_publish(JNIEnv *env, jobject self, jstring topic, jbyteArray payload) {
            const std::string input = byte_array(env, payload);
            return static_cast<jlong>(publish(*host_context_of(env, self), utf(env, topic), as_span(input)));
        }

        jboolean JNICALL host_subscribe(JNIEnv *env, jobject self, jstring topic) { return subscribe(*host_context_of(env, self), utf(env, topic)) ? JNI_TRUE : JNI_FALSE; }
        jboolean JNICALL host_unsubscribe(JNIEnv *env, jobject self, jstring topic) { return unsubscribe(*host_context_of(env, self), utf(env, topic)) ? JNI_TRUE : JNI_FALSE; }

        void create_jvm() {
            std::filesystem::path library_path;
            void *library = nullptr;
            std::string tried;
            for (const auto &candidate : jvm_candidates()) {
                tried += (tried.empty() ? "" : ", ") + candidate.string();
                if (!std::filesystem::exists(candidate)) continue;
                if ((library = open_library(candidate)) != nullptr) {
                    library_path = candidate;
                    break;
                }
            }
            if (library == nullptr) {
                g_jvm_error = "no Java runtime found (set JAVA_HOME or STURDY_JAVA_LIBRARY; looked for: " + tried + ")";
                return;
            }
            using CreateFn = jint(JNICALL *)(JavaVM **, void **, void *);
            auto create_vm = reinterpret_cast<CreateFn>(find_symbol(library, "JNI_CreateJavaVM"));
            if (create_vm == nullptr) {
                g_jvm_error = library_path.string() + " does not export JNI_CreateJavaVM";
                return;
            }
            std::string runtime = STURDY_JAVA_RUNTIME_CLASSES;
            if (const char *override_path = std::getenv("STURDY_JAVA_RUNTIME")) runtime = override_path;
            const std::string class_path = "-Djava.class.path=" + runtime;
            JavaVMOption options[3] = {};
            options[0].optionString = const_cast<char *>(class_path.c_str());
            options[1].optionString = const_cast<char *>("-Xshare:auto");
            options[2].optionString = const_cast<char *>("-XX:+DisableAttachMechanism");
            JavaVMInitArgs args{};
            args.version = JNI_VERSION_10;
            args.nOptions = 3;
            args.options = options;
            args.ignoreUnrecognized = JNI_TRUE;
            JNIEnv *env = nullptr;
            if (const jint status = create_vm(&g_jvm.vm, reinterpret_cast<void **>(&env), &args); status != JNI_OK || env == nullptr) {
                g_jvm_error = "JNI_CreateJavaVM failed with status " + std::to_string(status) + " (class path '" + runtime + "')";
                g_jvm.vm = nullptr;
                return;
            }
            jclass runner = env->FindClass("dev/sturdy/script/Runner");
            jclass host = env->FindClass("dev/sturdy/script/Host");
            if (runner == nullptr || host == nullptr) {
                const std::string why = take_exception(env);
                g_jvm_error = "the engine's Java classes (dev.sturdy.script.*) were not found on the class path '" + runtime + "' (set STURDY_JAVA_RUNTIME): " + why;
                return;
            }
            g_jvm.runner = static_cast<jclass>(env->NewGlobalRef(runner));
            auto method = [&](const char *name, const char *signature, bool is_static = false) {
                return is_static ? env->GetStaticMethodID(g_jvm.runner, name, signature) : env->GetMethodID(g_jvm.runner, name, signature);
            };
            g_jvm.create = method("create", "(Ljava/lang/String;Ljava/lang/String;JLjava/lang/String;[Ljava/lang/String;)Ldev/sturdy/script/Runner;", true);
            g_jvm.describe = method("describe", "(Ljava/lang/Throwable;)Ljava/lang/String;", true);
            g_jvm.start = method("start", "()V");
            g_jvm.update = method("update", "(DDJ)V");
            g_jvm.stop = method("stop", "()V");
            g_jvm.call = method("call", "(Ljava/lang/String;[B)[B");
            g_jvm.on_message = method("onMessage", "(Ljava/lang/String;Ljava/lang/String;[B)V");
            g_jvm.save_state = method("saveState", "()[B");
            g_jvm.restore_state = method("restoreState", "([B)Z");
            g_jvm.attach = method("attach", "(J[B)V");
            g_jvm.detach = method("detach", "(J)V");
            g_jvm.update_entity = method("updateEntity", "(JDDJ)V");
            g_jvm.supports_entities = method("supportsEntities", "()Z");
            g_jvm.close = method("close", "()V");
            g_jvm.host_context = env->GetFieldID(host, "context", "J");
            const JNINativeMethod natives[] = {
                {const_cast<char *>("log"), const_cast<char *>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void *>(host_log)},
                {const_cast<char *>("call"), const_cast<char *>("(Ljava/lang/String;[B)[B"), reinterpret_cast<void *>(host_call)},
                {const_cast<char *>("send"), const_cast<char *>("(Ljava/lang/String;Ljava/lang/String;[B)Z"), reinterpret_cast<void *>(host_send)},
                {const_cast<char *>("publish"), const_cast<char *>("(Ljava/lang/String;[B)J"), reinterpret_cast<void *>(host_publish)},
                {const_cast<char *>("subscribe"), const_cast<char *>("(Ljava/lang/String;)Z"), reinterpret_cast<void *>(host_subscribe)},
                {const_cast<char *>("unsubscribe"), const_cast<char *>("(Ljava/lang/String;)Z"), reinterpret_cast<void *>(host_unsubscribe)},
            };
            if (env->RegisterNatives(host, natives, static_cast<jint>(std::size(natives))) != JNI_OK || g_jvm.host_context == nullptr || env->ExceptionCheck()) {
                g_jvm_error = "could not bind dev.sturdy.script.Host to the engine: " + take_exception(env);
                g_jvm.vm = nullptr;
                return;
            }
            // The thread that created the JVM is attached as a normal thread; let it detach like the others at exit.
        }

        /// The JVM, created on first use; an error text when there is none.
        bool ensure_jvm(std::string &error) {
            std::call_once(g_jvm_once, create_jvm);
            if (g_jvm.vm == nullptr || g_jvm.runner == nullptr || g_jvm.create == nullptr) {
                error = g_jvm_error.empty() ? "the Java runtime could not be started" : g_jvm_error;
                return false;
            }
            return true;
        }

        // ---------------------------------------------------------------------------------------------------------------------------------
        // A script
        // ---------------------------------------------------------------------------------------------------------------------------------
        class JavaScript final : public Engine::ScriptInstance {
          public:
            JavaScript(std::string name) { context_.name = std::move(name); }

            ~JavaScript() override {
                if (runner_ == nullptr) return;
                if (JNIEnv *env = current_env()) {
                    env->CallVoidMethod(runner_, g_jvm.close);
                    take_exception(env);
                    env->DeleteGlobalRef(runner_);
                }
            }

            JavaScript(const JavaScript &) = delete;
            JavaScript &operator=(const JavaScript &) = delete;

            [[nodiscard]] Context &context() noexcept { return context_; }

            /// Creates the Java object; false with the reason when the class cannot be loaded or constructed.
            bool create(const std::string &class_name, const std::string &class_path, const std::vector<std::pair<std::string, std::string>> &options, std::string &error) {
                JNIEnv *env = current_env();
                if (env == nullptr) {
                    error = "could not attach this thread to the JVM";
                    return false;
                }
                jstring jclass_name = env->NewStringUTF(class_name.c_str());
                jstring jclass_path = env->NewStringUTF(class_path.c_str());
                jstring jname = env->NewStringUTF(context_.name.c_str());
                jclass string_class = env->FindClass("java/lang/String");
                jobjectArray flat = env->NewObjectArray(static_cast<jsize>(options.size() * 2), string_class, nullptr);
                for (std::size_t i = 0; i < options.size(); ++i) {
                    env->SetObjectArrayElement(flat, static_cast<jsize>(2 * i), env->NewStringUTF(options[i].first.c_str()));
                    env->SetObjectArrayElement(flat, static_cast<jsize>(2 * i + 1), env->NewStringUTF(options[i].second.c_str()));
                }
                jobject runner = env->CallStaticObjectMethod(g_jvm.runner, g_jvm.create, jclass_name, jclass_path, static_cast<jlong>(reinterpret_cast<std::intptr_t>(&context_)), jname, flat);
                error = take_exception(env);
                if (!error.empty() || runner == nullptr) {
                    if (error.empty()) error = "could not create the script";
                    return false;
                }
                runner_ = env->NewGlobalRef(runner);
                return true;
            }

            Engine::GameLogicResult start(Engine::Engine &engine) override {
                context_.engine = &engine;
                JNIEnv *env = current_env();
                env->CallVoidMethod(runner_, g_jvm.start);
                if (const std::string failure = take_exception(env); !failure.empty()) return std::unexpected(Support::error(failure));
                return {};
            }

            void update(Engine::Engine &, const Engine::ScriptTick &tick) override {
                JNIEnv *env = current_env();
                env->CallVoidMethod(runner_, g_jvm.update, tick.delta_seconds, tick.elapsed_seconds, static_cast<jlong>(tick.tick));
                if (const std::string failure = take_exception(env); !failure.empty()) throw std::runtime_error(failure);
            }

            void stop(Engine::Engine &) noexcept override {
                if (JNIEnv *env = current_env()) {
                    env->CallVoidMethod(runner_, g_jvm.stop);
                    if (const std::string failure = take_exception(env); !failure.empty()) Foundation::log_warn("[script {}] stop failed: {}", context_.name, failure);
                }
                context_.engine = nullptr;
            }

            std::optional<Engine::ScriptBytes> save_state() override {
                JNIEnv *env = current_env();
                auto state = static_cast<jbyteArray>(env->CallObjectMethod(runner_, g_jvm.save_state));
                if (const std::string failure = take_exception(env); !failure.empty()) {
                    Foundation::log_warn("[script {}] save_state failed: {}", context_.name, failure);
                    return std::nullopt;
                }
                if (state == nullptr) return std::nullopt;
                return to_bytes(byte_array(env, state));
            }

            bool restore_state(std::span<const std::byte> state) override {
                JNIEnv *env = current_env();
                const jboolean accepted = env->CallBooleanMethod(runner_, g_jvm.restore_state, to_java_bytes(env, state));
                if (const std::string failure = take_exception(env); !failure.empty()) {
                    Foundation::log_warn("[script {}] restore_state failed: {}", context_.name, failure);
                    return false;
                }
                return accepted == JNI_TRUE;
            }

            Engine::ScriptValue<Engine::ScriptBytes> call(std::string_view function, std::span<const std::byte> args) override {
                JNIEnv *env = current_env();
                const std::string name{function};
                auto result = static_cast<jbyteArray>(env->CallObjectMethod(runner_, g_jvm.call, env->NewStringUTF(name.c_str()), to_java_bytes(env, args)));
                if (const std::string failure = take_exception(env); !failure.empty()) return std::unexpected(Support::error(failure));
                return to_bytes(byte_array(env, result));
            }

            void on_message(const Engine::ScriptMessage &message) override {
                JNIEnv *env = current_env();
                env->CallVoidMethod(runner_, g_jvm.on_message, env->NewStringUTF(message.from.c_str()), env->NewStringUTF(message.topic.c_str()), to_java_bytes(env, message.payload));
                if (const std::string failure = take_exception(env); !failure.empty()) throw std::runtime_error(failure);
            }

            Engine::ScriptValue<void> attach(Engine::Engine &, Ecs::Entity entity, std::span<const std::byte> args) override {
                JNIEnv *env = current_env();
                if (env->CallBooleanMethod(runner_, g_jvm.supports_entities) != JNI_TRUE) return std::unexpected(Support::error("this script does not support entities (it overrides neither attach nor updateEntity)"));
                env->CallVoidMethod(runner_, g_jvm.attach, static_cast<jlong>(pack_entity(entity)), to_java_bytes(env, args));
                if (const std::string failure = take_exception(env); !failure.empty()) return std::unexpected(Support::error(failure));
                return {};
            }

            void detach(Engine::Engine &, Ecs::Entity entity) noexcept override {
                if (JNIEnv *env = current_env()) {
                    env->CallVoidMethod(runner_, g_jvm.detach, static_cast<jlong>(pack_entity(entity)));
                    if (const std::string failure = take_exception(env); !failure.empty()) Foundation::log_warn("[script {}] detach failed: {}", context_.name, failure);
                }
            }

            void update_entity(Engine::Engine &, Ecs::Entity entity, const Engine::ScriptTick &tick) override {
                JNIEnv *env = current_env();
                env->CallVoidMethod(runner_, g_jvm.update_entity, static_cast<jlong>(pack_entity(entity)), tick.delta_seconds, tick.elapsed_seconds, static_cast<jlong>(tick.tick));
                if (const std::string failure = take_exception(env); !failure.empty()) throw std::runtime_error(failure);
            }

          private:
            jobject runner_ = nullptr;
            Context context_;
        };

        class JavaLanguage final : public Engine::ScriptLanguage {
          public:
            [[nodiscard]] std::string name() const override { return "java"; }
            [[nodiscard]] std::vector<std::string> extensions() const override { return {".jar"}; }

            [[nodiscard]] Engine::ScriptValue<std::unique_ptr<Engine::ScriptInstance>> load(const Engine::ScriptSource &source) override {
                std::string error;
                if (!ensure_jvm(error)) return std::unexpected(Support::error(error));
                std::string class_name, class_path = source.path;
                for (const auto &[key, value] : source.options) {
                    if (key == "class") class_name = value;
                    else if (key == "classpath") class_path = value;
                }
                if (class_name.empty()) return std::unexpected(Support::error("a Java script needs the option 'class' naming the dev.sturdy.script.Script it loads"));
                auto script = std::make_unique<JavaScript>(source.name);
                if (!script->create(class_name, class_path, source.options, error)) return std::unexpected(Support::error(error));
                return std::unique_ptr<Engine::ScriptInstance>{std::move(script)};
            }
        };

    } // namespace

    bool register_java(Engine::ScriptRegistry &registry) { return registry.add_language(std::make_shared<JavaLanguage>()); }

} // namespace SFT::ScriptLanguages
