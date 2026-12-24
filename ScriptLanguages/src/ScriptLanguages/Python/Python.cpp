// Python 3 as a script language, with nothing to link: libpython is opened with the dynamic loader when the first Python script loads, and only the
// stable C ABI is used (so one build works with any Python 3.10 or newer on the machine). A program that never registers Python never links this file.
//
// All Python scripts share one interpreter (the process has one libpython); each script gets its own module namespace, so two scripts cannot see each
// other's globals. Every call takes the interpreter's GIL for its duration (PyGILState), so scripts may be driven from any thread.
//
// Set STURDY_PYTHON_LIBRARY to a specific libpython to use instead of searching for one.

#include <ScriptLanguages/ScriptLanguages.hpp>
#include <ScriptLanguages/Support.hpp>

#include <Foundation/DynamicLibrary.hpp>

#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>

namespace SFT::ScriptLanguages {

    namespace {

        using namespace Support;

        struct PyObject;
        struct PyMethodDef {
            const char *name;
            PyObject *(*function)(PyObject *, PyObject *);
            int flags;
            const char *doc;
        };
        constexpr int kMethVarArgs = 0x0001;
        constexpr int kFileInput = 257; // Py_file_input

        /// The pieces of the stable C ABI this adapter uses, resolved from the loaded libpython.
        struct Api {
            Foundation::DynamicLibrary library;
            void (*Py_InitializeEx)(int) = nullptr;
            int (*Py_IsInitialized)() = nullptr;
            void *(*PyEval_SaveThread)() = nullptr;
            int (*PyGILState_Ensure)() = nullptr;
            void (*PyGILState_Release)(int) = nullptr;
            void (*Py_IncRef)(PyObject *) = nullptr;
            void (*Py_DecRef)(PyObject *) = nullptr;
            PyObject *(*PyDict_New)() = nullptr;
            int (*PyDict_SetItemString)(PyObject *, const char *, PyObject *) = nullptr;
            PyObject *(*PyDict_GetItemString)(PyObject *, const char *) = nullptr;
            PyObject *(*PyImport_AddModule)(const char *) = nullptr;
            PyObject *(*PyImport_ImportModule)(const char *) = nullptr;
            PyObject *(*PyModule_GetDict)(PyObject *) = nullptr;
            PyObject *(*Py_CompileString)(const char *, const char *, int) = nullptr;
            PyObject *(*PyEval_EvalCode)(PyObject *, PyObject *, PyObject *) = nullptr;
            PyObject *(*PyObject_CallObject)(PyObject *, PyObject *) = nullptr;
            PyObject *(*PyObject_GetAttrString)(PyObject *, const char *) = nullptr;
            int (*PyObject_SetAttrString)(PyObject *, const char *, PyObject *) = nullptr;
            PyObject *(*PyObject_Str)(PyObject *) = nullptr;
            int (*PyObject_IsInstance)(PyObject *, PyObject *) = nullptr;
            int (*PyCallable_Check)(PyObject *) = nullptr;
            PyObject *(*PyTuple_New)(std::ptrdiff_t) = nullptr;
            int (*PyTuple_SetItem)(PyObject *, std::ptrdiff_t, PyObject *) = nullptr;
            PyObject *(*PyTuple_GetItem)(PyObject *, std::ptrdiff_t) = nullptr;
            std::ptrdiff_t (*PyTuple_Size)(PyObject *) = nullptr;
            PyObject *(*PyBytes_FromStringAndSize)(const char *, std::ptrdiff_t) = nullptr;
            int (*PyBytes_AsStringAndSize)(PyObject *, char **, std::ptrdiff_t *) = nullptr;
            PyObject *(*PyUnicode_FromStringAndSize)(const char *, std::ptrdiff_t) = nullptr;
            const char *(*PyUnicode_AsUTF8AndSize)(PyObject *, std::ptrdiff_t *) = nullptr;
            PyObject *(*PyFloat_FromDouble)(double) = nullptr;
            PyObject *(*PyLong_FromLongLong)(long long) = nullptr;
            PyObject *(*PyLong_FromUnsignedLongLong)(unsigned long long) = nullptr;
            PyObject *(*PyBool_FromLong)(long) = nullptr;
            PyObject *(*Py_BuildValue)(const char *, ...) = nullptr;
            PyObject *(*PyCFunction_NewEx)(PyMethodDef *, PyObject *, PyObject *) = nullptr;
            PyObject *(*PyCapsule_New)(void *, const char *, void (*)(PyObject *)) = nullptr;
            void *(*PyCapsule_GetPointer)(PyObject *, const char *) = nullptr;
            PyObject *(*PyErr_Occurred)() = nullptr;
            void (*PyErr_Clear)() = nullptr;
            void (*PyErr_SetString)(PyObject *, const char *) = nullptr;
            PyObject *(*PyErr_GetRaisedException)() = nullptr;
            void (*PyErr_Fetch)(PyObject **, PyObject **, PyObject **) = nullptr;
            void (*PyErr_NormalizeException)(PyObject **, PyObject **, PyObject **) = nullptr;
            PyObject **PyExc_RuntimeError = nullptr;
            PyObject *bytes_type = nullptr;
            PyObject *unicode_type = nullptr;
            PyObject *host_namespace_type = nullptr;
        };

        template <class Fn>
        bool bind(Api &api, Fn &target, const char *name) {
            target = api.library.symbol_as<Fn>(name);
            return target != nullptr;
        }

        std::vector<std::string> library_candidates() {
            std::vector<std::string> names;
            if (const char *override_path = std::getenv("STURDY_PYTHON_LIBRARY"); override_path != nullptr && *override_path != '\0') {
                names.emplace_back(override_path);
                return names;
            }
#if defined(_WIN32)
            for (int minor = 20; minor >= 10; --minor) names.push_back("python3" + std::to_string(minor) + ".dll");
            names.emplace_back("python3.dll");
#elif defined(__APPLE__)
            for (int minor = 20; minor >= 10; --minor) names.push_back("libpython3." + std::to_string(minor) + ".dylib");
            names.emplace_back("/Library/Frameworks/Python.framework/Versions/Current/Python");
#else
            for (int minor = 20; minor >= 10; --minor) {
                names.push_back("libpython3." + std::to_string(minor) + ".so.1.0");
                names.push_back("libpython3." + std::to_string(minor) + ".so");
            }
            names.emplace_back("libpython3.so");
#endif
            return names;
        }

        /// The process's one Python: loaded and initialized on first use, kept for the life of the process (finalizing and re-initializing an
        /// embedded interpreter is not something Python promises to survive).
        class Interpreter {
          public:
            static Interpreter &instance() {
                static Interpreter interpreter;
                return interpreter;
            }

            /// Loads libpython and starts the interpreter; returns a message when that is impossible.
            [[nodiscard]] std::string ensure() {
                std::lock_guard lock{mutex_};
                if (ready_) return {};
                if (!failure_.empty()) return failure_;
                failure_ = initialize();
                ready_ = failure_.empty();
                return failure_;
            }

            Api api;

          private:
            std::string initialize() {
                std::string tried;
                for (const std::string &candidate : library_candidates()) {
                    if (api.library.load(candidate)) {
                        tried.clear();
                        break;
                    }
                    tried += (tried.empty() ? "" : ", ") + candidate;
                }
                if (!api.library.is_loaded()) {
                    return "no Python 3 library could be loaded (tried " + tried + "); install Python 3.10 or newer or set STURDY_PYTHON_LIBRARY";
                }
                bool ok = true;
#define BIND(name) ok &= bind(api, api.name, #name)
                BIND(Py_InitializeEx); BIND(Py_IsInitialized); BIND(PyEval_SaveThread); BIND(PyGILState_Ensure); BIND(PyGILState_Release);
                BIND(Py_IncRef); BIND(Py_DecRef); BIND(PyDict_New); BIND(PyDict_SetItemString); BIND(PyDict_GetItemString);
                BIND(PyImport_AddModule); BIND(PyImport_ImportModule); BIND(PyModule_GetDict); BIND(Py_CompileString); BIND(PyEval_EvalCode);
                BIND(PyObject_CallObject); BIND(PyObject_GetAttrString); BIND(PyObject_SetAttrString); BIND(PyObject_Str); BIND(PyObject_IsInstance);
                BIND(PyCallable_Check); BIND(PyTuple_New); BIND(PyTuple_SetItem); BIND(PyTuple_GetItem); BIND(PyTuple_Size);
                BIND(PyBytes_FromStringAndSize); BIND(PyBytes_AsStringAndSize); BIND(PyUnicode_FromStringAndSize); BIND(PyUnicode_AsUTF8AndSize);
                BIND(PyFloat_FromDouble); BIND(PyLong_FromLongLong); BIND(PyLong_FromUnsignedLongLong); BIND(PyBool_FromLong); BIND(Py_BuildValue); BIND(PyCFunction_NewEx);
                BIND(PyCapsule_New); BIND(PyCapsule_GetPointer); BIND(PyErr_Occurred); BIND(PyErr_Clear); BIND(PyErr_SetString);
#undef BIND
                if (!ok) return "the Python library does not export the C API this adapter needs (Python 3.10 or newer is required)";
                api.PyErr_GetRaisedException = api.library.symbol_as<PyObject *(*)()>("PyErr_GetRaisedException"); // 3.12+
                api.PyErr_Fetch = api.library.symbol_as<void (*)(PyObject **, PyObject **, PyObject **)>("PyErr_Fetch");
                api.PyErr_NormalizeException = api.library.symbol_as<void (*)(PyObject **, PyObject **, PyObject **)>("PyErr_NormalizeException");
                api.PyExc_RuntimeError = api.library.symbol_as<PyObject **>("PyExc_RuntimeError");
                api.bytes_type = api.library.symbol_as<PyObject *>("PyBytes_Type");
                api.unicode_type = api.library.symbol_as<PyObject *>("PyUnicode_Type");
                if (api.PyExc_RuntimeError == nullptr || api.bytes_type == nullptr || api.unicode_type == nullptr) {
                    return "the Python library does not export the types this adapter needs";
                }
                if (api.Py_IsInitialized() == 0) {
                    api.Py_InitializeEx(0); // 0: no signal handlers, the host application owns those
                    api.PyEval_SaveThread(); // release the GIL the initializing thread holds; every call below takes it with PyGILState
                }
                return {};
            }

            std::mutex mutex_;
            bool ready_ = false;
            std::string failure_;
        };

        /// Holds the GIL for a scope.
        class Gil {
          public:
            explicit Gil(Api &api) : api_(api), state_(api.PyGILState_Ensure()) {}
            ~Gil() { api_.PyGILState_Release(state_); }
            Gil(const Gil &) = delete;
            Gil &operator=(const Gil &) = delete;

          private:
            Api &api_;
            int state_;
        };

        /// An owned reference.
        class Ref {
          public:
            Ref() = default;
            Ref(Api &api, PyObject *object) : api_(&api), object_(object) {}
            ~Ref() { reset(); }
            Ref(const Ref &) = delete;
            Ref &operator=(const Ref &) = delete;
            Ref(Ref &&other) noexcept : api_(other.api_), object_(other.object_) { other.object_ = nullptr; }
            Ref &operator=(Ref &&other) noexcept {
                if (this != &other) {
                    reset();
                    api_ = other.api_;
                    object_ = other.object_;
                    other.object_ = nullptr;
                }
                return *this;
            }
            void reset() {
                if (object_ != nullptr && api_ != nullptr) api_->Py_DecRef(object_);
                object_ = nullptr;
            }
            [[nodiscard]] PyObject *get() const noexcept { return object_; }
            [[nodiscard]] explicit operator bool() const noexcept { return object_ != nullptr; }
            /// Gives up ownership (for functions that steal a reference).
            PyObject *release() noexcept {
                PyObject *object = object_;
                object_ = nullptr;
                return object;
            }

          private:
            Api *api_ = nullptr;
            PyObject *object_ = nullptr;
        };

        Api &py() { return Interpreter::instance().api; }

        /// The pending exception as formatted text (a traceback), clearing it.
        std::string take_error() {
            Api &api = py();
            PyObject *type = nullptr, *value = nullptr, *traceback = nullptr;
            Ref exception;
            if (api.PyErr_GetRaisedException != nullptr) {
                exception = Ref(api, api.PyErr_GetRaisedException());
            } else {
                api.PyErr_Fetch(&type, &value, &traceback);
                api.PyErr_NormalizeException(&type, &value, &traceback);
                exception = Ref(api, value);
                if (type != nullptr) api.Py_DecRef(type);
                if (traceback != nullptr) api.Py_DecRef(traceback);
            }
            if (!exception) return "unknown Python error";
            std::string text;
            if (Ref module{api, api.PyImport_ImportModule("traceback")}) {
                if (Ref function{api, api.PyObject_GetAttrString(module.get(), "format_exception")}) {
                    Ref arguments{api, api.PyTuple_New(1)};
                    api.Py_IncRef(exception.get());
                    api.PyTuple_SetItem(arguments.get(), 0, exception.get());
                    if (Ref lines{api, api.PyObject_CallObject(function.get(), arguments.get())}) {
                        Ref empty{api, api.PyUnicode_FromStringAndSize("", 0)};
                        if (Ref joined{api, api.PyObject_GetAttrString(empty.get(), "join")}) {
                            Ref join_arguments{api, api.PyTuple_New(1)};
                            api.Py_IncRef(lines.get());
                            api.PyTuple_SetItem(join_arguments.get(), 0, lines.get());
                            if (Ref all{api, api.PyObject_CallObject(joined.get(), join_arguments.get())}) {
                                std::ptrdiff_t length = 0;
                                if (const char *data = api.PyUnicode_AsUTF8AndSize(all.get(), &length)) text.assign(data, static_cast<std::size_t>(length));
                            }
                        }
                    }
                }
            }
            if (api.PyErr_Occurred() != nullptr) api.PyErr_Clear();
            if (text.empty()) {
                if (Ref shown{api, api.PyObject_Str(exception.get())}) {
                    std::ptrdiff_t length = 0;
                    if (const char *data = api.PyUnicode_AsUTF8AndSize(shown.get(), &length)) text.assign(data, static_cast<std::size_t>(length));
                }
                if (api.PyErr_Occurred() != nullptr) api.PyErr_Clear();
            }
            return text.empty() ? "unknown Python error" : text;
        }

        /// A str or bytes argument as raw bytes; false (with a Python TypeError set) for anything else.
        bool bytes_of(PyObject *object, std::string &out) {
            Api &api = py();
            char *data = nullptr;
            std::ptrdiff_t length = 0;
            if (api.PyObject_IsInstance(object, api.bytes_type) == 1) {
                if (api.PyBytes_AsStringAndSize(object, &data, &length) != 0) return false;
                out.assign(data, static_cast<std::size_t>(length));
                return true;
            }
            if (api.PyObject_IsInstance(object, api.unicode_type) == 1) {
                const char *text = api.PyUnicode_AsUTF8AndSize(object, &length);
                if (text == nullptr) return false;
                out.assign(text, static_cast<std::size_t>(length));
                return true;
            }
            api.PyErr_SetString(*api.PyExc_RuntimeError, "expected bytes or str");
            return false;
        }

        Context *context_of(PyObject *self) { return static_cast<Context *>(py().PyCapsule_GetPointer(self, "sturdy.script.context")); }

        std::span<const std::byte> as_span(const std::string &text) { return {reinterpret_cast<const std::byte *>(text.data()), text.size()}; }

        PyObject *none() { return py().Py_BuildValue(""); }

        bool argument(PyObject *arguments, int index, std::string &out) {
            Api &api = py();
            if (index >= api.PyTuple_Size(arguments)) {
                out.clear();
                return true;
            }
            return bytes_of(api.PyTuple_GetItem(arguments, index), out);
        }

        PyObject *host_log(PyObject *self, PyObject *arguments) {
            std::string level, text;
            if (!argument(arguments, 0, level) || !argument(arguments, 1, text)) return nullptr;
            log(*context_of(self), level, text);
            return none();
        }

        PyObject *host_call(PyObject *self, PyObject *arguments) {
            std::string function, payload;
            if (!argument(arguments, 0, function) || !argument(arguments, 1, payload)) return nullptr;
            auto result = call(function, as_span(payload));
            if (!result) {
                py().PyErr_SetString(*py().PyExc_RuntimeError, message_of(result.error()).c_str());
                return nullptr;
            }
            return py().PyBytes_FromStringAndSize(reinterpret_cast<const char *>(result->data()), static_cast<std::ptrdiff_t>(result->size()));
        }

        PyObject *host_send(PyObject *self, PyObject *arguments) {
            std::string script, topic, payload;
            if (!argument(arguments, 0, script) || !argument(arguments, 1, topic) || !argument(arguments, 2, payload)) return nullptr;
            return py().PyBool_FromLong(send(*context_of(self), script, topic, as_span(payload)) ? 1 : 0);
        }

        PyObject *host_publish(PyObject *self, PyObject *arguments) {
            std::string topic, payload;
            if (!argument(arguments, 0, topic) || !argument(arguments, 1, payload)) return nullptr;
            return py().PyLong_FromLongLong(static_cast<long long>(publish(*context_of(self), topic, as_span(payload))));
        }

        PyObject *host_subscribe(PyObject *self, PyObject *arguments) {
            std::string topic;
            if (!argument(arguments, 0, topic)) return nullptr;
            return py().PyBool_FromLong(subscribe(*context_of(self), topic) ? 1 : 0);
        }

        PyObject *host_unsubscribe(PyObject *self, PyObject *arguments) {
            std::string topic;
            if (!argument(arguments, 0, topic)) return nullptr;
            return py().PyBool_FromLong(unsubscribe(*context_of(self), topic) ? 1 : 0);
        }

        PyMethodDef g_methods[] = {
            {"log", host_log, kMethVarArgs, "host.log(level, text)"},
            {"call", host_call, kMethVarArgs, "host.call(function, payload) -> bytes"},
            {"send", host_send, kMethVarArgs, "host.send(script, topic, payload) -> bool"},
            {"publish", host_publish, kMethVarArgs, "host.publish(topic, payload) -> int"},
            {"subscribe", host_subscribe, kMethVarArgs, "host.subscribe(topic) -> bool"},
            {"unsubscribe", host_unsubscribe, kMethVarArgs, "host.unsubscribe(topic) -> bool"},
        };

        class PythonScript final : public Engine::ScriptInstance {
          public:
            PythonScript(std::string name, Ref globals) : globals_(std::move(globals)) { context_.name = std::move(name); }

            ~PythonScript() override {
                Gil gil{py()};
                globals_.reset();
            }

            PythonScript(const PythonScript &) = delete;
            PythonScript &operator=(const PythonScript &) = delete;

            [[nodiscard]] Context &context() noexcept { return context_; }
            [[nodiscard]] PyObject *globals() const noexcept { return globals_.get(); }

            Engine::GameLogicResult start(Engine::Engine &engine) override {
                context_.engine = &engine;
                std::string failure;
                Gil gil{py()};
                if (!invoke("start", {}, nullptr, failure)) return std::unexpected(Support::error(failure));
                return {};
            }

            void update(Engine::Engine &, const Engine::ScriptTick &tick) override {
                Api &api = py();
                Gil gil{api};
                if (!has_function("update")) return;
                std::vector<Ref> arguments;
                arguments.emplace_back(api, api.PyFloat_FromDouble(tick.delta_seconds));
                arguments.emplace_back(api, api.PyFloat_FromDouble(tick.elapsed_seconds));
                arguments.emplace_back(api, api.PyLong_FromLongLong(static_cast<long long>(tick.tick)));
                std::string failure;
                if (!invoke("update", arguments, nullptr, failure)) throw std::runtime_error(failure);
            }

            void stop(Engine::Engine &) noexcept override {
                try {
                    Gil gil{py()};
                    std::string failure;
                    (void)invoke("stop", {}, nullptr, failure);
                    if (!failure.empty()) Foundation::log_warn("[script {}] stop failed: {}", context_.name, failure);
                } catch (...) {
                }
                context_.engine = nullptr;
            }

            std::optional<Engine::ScriptBytes> save_state() override {
                Gil gil{py()};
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
                Api &api = py();
                Gil gil{api};
                if (!has_function("restore_state")) return true;
                std::vector<Ref> arguments;
                arguments.emplace_back(api, api.PyBytes_FromStringAndSize(reinterpret_cast<const char *>(state.data()), static_cast<std::ptrdiff_t>(state.size())));
                std::string failure;
                const bool ok = invoke("restore_state", arguments, nullptr, failure);
                if (!ok) Foundation::log_warn("[script {}] restore_state failed: {}", context_.name, failure);
                return ok;
            }

            Engine::ScriptValue<Engine::ScriptBytes> call(std::string_view function, std::span<const std::byte> args) override {
                Api &api = py();
                Gil gil{api};
                const std::string name{function};
                if (!has_function(name.c_str())) return std::unexpected(Support::error("no function '" + name + "'"));
                std::vector<Ref> arguments;
                arguments.emplace_back(api, api.PyBytes_FromStringAndSize(reinterpret_cast<const char *>(args.data()), static_cast<std::ptrdiff_t>(args.size())));
                Engine::ScriptBytes out;
                std::string failure;
                if (!invoke(name.c_str(), arguments, &out, failure)) return std::unexpected(Support::error(failure));
                return out;
            }

            // Per-entity use. The entity is one int (`Support::pack_entity`). A script supports entities when it defines `attach` or `update_entity`;
            // `attach(entity, args)` refuses by raising (or by returning False).
            Engine::ScriptValue<void> attach(Engine::Engine &, Ecs::Entity entity, std::span<const std::byte> args) override {
                Api &api = py();
                Gil gil{api};
                if (!has_function("attach") && !has_function("update_entity")) return Engine::ScriptInstance::attach(*context_.engine, entity, args);
                if (!has_function("attach")) return {};
                std::vector<Ref> arguments;
                arguments.emplace_back(api, api.PyLong_FromUnsignedLongLong(Support::pack_entity(entity)));
                arguments.emplace_back(api, api.PyBytes_FromStringAndSize(reinterpret_cast<const char *>(args.data()), static_cast<std::ptrdiff_t>(args.size())));
                Engine::ScriptBytes out;
                std::string failure;
                if (!invoke("attach", arguments, &out, failure)) return std::unexpected(Support::error(failure));
                if (Support::to_string(out) == "False") return std::unexpected(Support::error("the script's attach returned False"));
                return {};
            }

            void detach(Engine::Engine &, Ecs::Entity entity) noexcept override {
                try {
                    Api &api = py();
                    Gil gil{api};
                    if (!has_function("detach")) return;
                    std::vector<Ref> arguments;
                    arguments.emplace_back(api, api.PyLong_FromUnsignedLongLong(Support::pack_entity(entity)));
                    std::string failure;
                    if (!invoke("detach", arguments, nullptr, failure)) Foundation::log_warn("[script {}] detach failed: {}", context_.name, failure);
                } catch (...) {
                }
            }

            void update_entity(Engine::Engine &, Ecs::Entity entity, const Engine::ScriptTick &tick) override {
                Api &api = py();
                Gil gil{api};
                if (!has_function("update_entity")) return;
                std::vector<Ref> arguments;
                arguments.emplace_back(api, api.PyLong_FromUnsignedLongLong(Support::pack_entity(entity)));
                arguments.emplace_back(api, api.PyFloat_FromDouble(tick.delta_seconds));
                arguments.emplace_back(api, api.PyFloat_FromDouble(tick.elapsed_seconds));
                arguments.emplace_back(api, api.PyLong_FromLongLong(static_cast<long long>(tick.tick)));
                std::string failure;
                if (!invoke("update_entity", arguments, nullptr, failure)) throw std::runtime_error(failure);
            }

            void on_message(const Engine::ScriptMessage &message) override {
                Api &api = py();
                Gil gil{api};
                if (!has_function("on_message")) return;
                std::vector<Ref> arguments;
                arguments.emplace_back(api, api.PyUnicode_FromStringAndSize(message.from.data(), static_cast<std::ptrdiff_t>(message.from.size())));
                arguments.emplace_back(api, api.PyUnicode_FromStringAndSize(message.topic.data(), static_cast<std::ptrdiff_t>(message.topic.size())));
                arguments.emplace_back(api, api.PyBytes_FromStringAndSize(reinterpret_cast<const char *>(message.payload.data()),
                                                                          static_cast<std::ptrdiff_t>(message.payload.size())));
                std::string failure;
                if (!invoke("on_message", arguments, nullptr, failure)) throw std::runtime_error(failure);
            }

          private:
            bool has_function(const char *name) {
                Api &api = py();
                PyObject *value = api.PyDict_GetItemString(globals_.get(), name); // borrowed
                return value != nullptr && api.PyCallable_Check(value) != 0;
            }

            /// Calls the global `name` (a missing optional callback is fine); the GIL is held. A str/bytes result becomes the bytes, None empty.
            bool invoke(const char *name, const std::vector<Ref> &arguments, Engine::ScriptBytes *result, std::string &failure) {
                Api &api = py();
                if (!has_function(name)) return true;
                PyObject *function = api.PyDict_GetItemString(globals_.get(), name);
                Ref tuple{api, api.PyTuple_New(static_cast<std::ptrdiff_t>(arguments.size()))};
                for (std::size_t i = 0; i < arguments.size(); ++i) {
                    api.Py_IncRef(arguments[i].get());
                    api.PyTuple_SetItem(tuple.get(), static_cast<std::ptrdiff_t>(i), arguments[i].get()); // steals the reference we just added
                }
                Ref value{api, api.PyObject_CallObject(function, tuple.get())};
                if (!value) {
                    failure = take_error();
                    return false;
                }
                if (result != nullptr) {
                    std::string text;
                    PyObject *shown = value.get();
                    Ref converted;
                    if (api.PyObject_IsInstance(shown, api.bytes_type) != 1 && api.PyObject_IsInstance(shown, api.unicode_type) != 1) {
                        PyObject *none_value = none();
                        const bool is_none = shown == none_value;
                        api.Py_DecRef(none_value);
                        if (!is_none) {
                            converted = Ref(api, api.PyObject_Str(shown));
                            shown = converted.get();
                        } else {
                            shown = nullptr;
                        }
                    }
                    if (shown != nullptr) {
                        if (!bytes_of(shown, text)) {
                            failure = take_error();
                            return false;
                        }
                        *result = to_bytes(text);
                    }
                }
                return true;
            }

            Ref globals_;
            Context context_;
        };

        class PythonLanguage final : public Engine::ScriptLanguage {
          public:
            [[nodiscard]] std::string name() const override { return "python"; }
            [[nodiscard]] std::vector<std::string> extensions() const override { return {".py"}; }

            [[nodiscard]] Engine::ScriptValue<std::unique_ptr<Engine::ScriptInstance>> load(const Engine::ScriptSource &source) override {
                if (std::string problem = Interpreter::instance().ensure(); !problem.empty()) return std::unexpected(Support::error(problem));
                Api &api = py();
                Gil gil{api};

                // The script's namespace: a fresh dict with the builtins, a name, and the `host` object.
                Ref globals{api, api.PyDict_New()};
                PyObject *builtins = api.PyModule_GetDict(api.PyImport_AddModule("builtins")); // borrowed
                api.PyDict_SetItemString(globals.get(), "__builtins__", builtins);
                Ref module_name{api, api.PyUnicode_FromStringAndSize(source.name.data(), static_cast<std::ptrdiff_t>(source.name.size()))};
                api.PyDict_SetItemString(globals.get(), "__name__", module_name.get());

                auto script = std::make_unique<PythonScript>(source.name.cpp_string(), std::move(globals));
                Ref capsule{api, api.PyCapsule_New(&script->context(), "sturdy.script.context", nullptr)};
                Ref types{api, api.PyImport_ImportModule("types")};
                Ref simple{api, types ? api.PyObject_GetAttrString(types.get(), "SimpleNamespace") : nullptr};
                Ref empty_arguments{api, api.PyTuple_New(0)};
                Ref host{api, simple ? api.PyObject_CallObject(simple.get(), empty_arguments.get()) : nullptr};
                if (!host) return std::unexpected(Support::error("could not create the host object: " + take_error()));
                for (PyMethodDef &method : g_methods) {
                    // Each function keeps its own reference to the capsule (its `self`), which carries the script's context.
                    Ref function{api, api.PyCFunction_NewEx(&method, capsule.get(), nullptr)};
                    if (!function || api.PyObject_SetAttrString(host.get(), method.name, function.get()) != 0) {
                        return std::unexpected(Support::error(std::string("could not create host.") + method.name + ": " + take_error()));
                    }
                }
                api.PyObject_SetAttrString(host.get(), "name", module_name.get());
                api.PyDict_SetItemString(script->globals(), "host", host.get());

                const std::string filename = source.path.empty() ? source.name.cpp_string() : source.path.string();
                const std::string code(reinterpret_cast<const char *>(source.code.data()), source.code.size());
                Ref compiled{api, api.Py_CompileString(code.c_str(), filename.c_str(), kFileInput)};
                if (!compiled) return std::unexpected(Support::error(take_error()));
                Ref result{api, api.PyEval_EvalCode(compiled.get(), script->globals(), script->globals())};
                if (!result) return std::unexpected(Support::error(take_error()));
                return std::unique_ptr<Engine::ScriptInstance>{std::move(script)};
            }
        };

    } // namespace

    bool register_python(Engine::ScriptRegistry &registry) { return registry.add_language(std::make_shared<PythonLanguage>()); }

} // namespace SFT::ScriptLanguages
