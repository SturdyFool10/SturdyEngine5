// .NET as a script language. The runtime is not linked: `hostfxr` is opened at run time, the first time a .NET script loads, and the runtime lives for the life of
// the process (it cannot be created twice). A program that never registers .NET never links this file.
//
// A script is a class implementing `Sturdy.Script.IScript` (DotNet/managed/IScript.cs) in any assembly that references `Sturdy.Script.dll`. The `assembly` load option
// (or the source's path) is that assembly and the `class` option the class's full name; each load gets a collectible load context of its own, so a hot reload loads the
// new assembly. The engine's managed half (`Sturdy.Script.dll` and its `.runtimeconfig.json`) is found through `$STURDY_DOTNET_RUNTIME` or the directory this
// build put it in; the runtime itself through `$DOTNET_ROOT` (the folder holding `host/fxr`) or the usual install locations.

#include <ScriptLanguages/ScriptLanguages.hpp>
#include <ScriptLanguages/Support.hpp>

#include <algorithm>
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

#ifndef STURDY_DOTNET_RUNTIME_DIR
#define STURDY_DOTNET_RUNTIME_DIR ""
#endif
#ifndef STURDY_DOTNET_ROOT
#define STURDY_DOTNET_ROOT ""
#endif

namespace SFT::ScriptLanguages {

    namespace {

        using namespace Support;

#if defined(_WIN32)
        using char_t = wchar_t;
#define STURDY_CALL __cdecl
        std::basic_string<char_t> native_text(const std::string &text) { return std::filesystem::path{text}.wstring(); }
#else
        using char_t = char;
#define STURDY_CALL
        std::basic_string<char_t> native_text(const std::string &text) { return text; }
#endif

        // hostfxr.h / coreclr_delegates.h, the parts used (their ABI is stable and C).
        using hostfxr_handle = void *;
        struct hostfxr_initialize_parameters {
            std::size_t size;
            const char_t *host_path;
            const char_t *dotnet_root;
        };
        using initialize_fn = int(STURDY_CALL *)(const char_t *runtime_config_path, const hostfxr_initialize_parameters *parameters, hostfxr_handle *handle);
        using get_delegate_fn = int(STURDY_CALL *)(hostfxr_handle, int type, void **delegate);
        using close_fn = int(STURDY_CALL *)(hostfxr_handle);
        using load_assembly_fn = int(STURDY_CALL *)(const char_t *assembly_path, const char_t *type_name, const char_t *method_name, const char_t *delegate_type_name, void *reserved, void **delegate);
        constexpr int kLoadAssemblyAndGetFunctionPointer = 5;
        const char_t *const kUnmanagedCallersOnly = reinterpret_cast<const char_t *>(-1);

        // The engine functions the managed half calls, in the order of Sturdy.Script.HostTable.
        struct HostTable {
            void(STURDY_CALL *log)(void *context, const char *level, std::size_t level_length, const char *text, std::size_t length);
            int(STURDY_CALL *host_call)(void *context, const char *function, std::size_t function_length, const char *payload, std::size_t length);
            int(STURDY_CALL *send)(void *context, const char *script, std::size_t, const char *topic, std::size_t, const char *payload, std::size_t);
            long long(STURDY_CALL *publish)(void *context, const char *topic, std::size_t, const char *payload, std::size_t);
            int(STURDY_CALL *subscribe)(void *context, const char *topic, std::size_t);
            int(STURDY_CALL *unsubscribe)(void *context, const char *topic, std::size_t);
            void(STURDY_CALL *set_result)(const char *bytes, std::size_t length);
            void(STURDY_CALL *set_error)(const char *bytes, std::size_t length);
            std::size_t(STURDY_CALL *result_size)();
            void(STURDY_CALL *result_copy)(char *destination);
        };

        // Results and errors cross the boundary through a per-thread slot (both sides run on the calling thread, one call at a time).
        thread_local std::string t_result;
        thread_local std::string t_error;

        std::string view(const char *bytes, std::size_t length) { return std::string{bytes, length}; }
        std::span<const std::byte> span_of(const std::string &text) { return {reinterpret_cast<const std::byte *>(text.data()), text.size()}; }

        void STURDY_CALL native_log(void *context, const char *level, std::size_t level_length, const char *text, std::size_t length) {
            log(*static_cast<Context *>(context), view(level, level_length), view(text, length));
        }
        int STURDY_CALL native_call(void *, const char *function, std::size_t function_length, const char *payload, std::size_t length) {
            const std::string input = view(payload, length);
            auto result = call(view(function, function_length), span_of(input));
            if (!result) {
                t_error = message_of(result.error());
                return 0;
            }
            t_result.assign(reinterpret_cast<const char *>(result->data()), result->size());
            return 1;
        }
        int STURDY_CALL native_send(void *context, const char *script, std::size_t script_length, const char *topic, std::size_t topic_length, const char *payload, std::size_t length) {
            const std::string input = view(payload, length);
            return send(*static_cast<Context *>(context), view(script, script_length), view(topic, topic_length), span_of(input)) ? 1 : 0;
        }
        long long STURDY_CALL native_publish(void *context, const char *topic, std::size_t topic_length, const char *payload, std::size_t length) {
            const std::string input = view(payload, length);
            return static_cast<long long>(publish(*static_cast<Context *>(context), view(topic, topic_length), span_of(input)));
        }
        int STURDY_CALL native_subscribe(void *context, const char *topic, std::size_t length) { return subscribe(*static_cast<Context *>(context), view(topic, length)) ? 1 : 0; }
        int STURDY_CALL native_unsubscribe(void *context, const char *topic, std::size_t length) { return unsubscribe(*static_cast<Context *>(context), view(topic, length)) ? 1 : 0; }
        void STURDY_CALL native_set_result(const char *bytes, std::size_t length) { t_result.assign(bytes, length); }
        void STURDY_CALL native_set_error(const char *bytes, std::size_t length) { t_error.assign(bytes, length); }
        std::size_t STURDY_CALL native_result_size() { return t_result.size(); }
        void STURDY_CALL native_result_copy(char *destination) { std::copy(t_result.begin(), t_result.end(), destination); }

        // ---------------------------------------------------------------------------------------------------------------------------------
        // The runtime
        // ---------------------------------------------------------------------------------------------------------------------------------
        struct Managed {
            int(STURDY_CALL *create)(const char *, std::size_t, const char *, std::size_t, void *, const char *, std::size_t, const char *, std::size_t, void **) = nullptr;
            void(STURDY_CALL *release)(void *) = nullptr;
            int(STURDY_CALL *start)(void *) = nullptr;
            int(STURDY_CALL *update)(void *, double, double, unsigned long long) = nullptr;
            int(STURDY_CALL *stop)(void *) = nullptr;
            int(STURDY_CALL *call)(void *, const char *, std::size_t, const char *, std::size_t) = nullptr;
            int(STURDY_CALL *on_message)(void *, const char *, std::size_t, const char *, std::size_t, const char *, std::size_t) = nullptr;
            int(STURDY_CALL *save_state)(void *) = nullptr;
            int(STURDY_CALL *restore_state)(void *, const char *, std::size_t) = nullptr;
            int(STURDY_CALL *supports_entities)(void *) = nullptr;
            int(STURDY_CALL *attach)(void *, unsigned long long, const char *, std::size_t) = nullptr;
            int(STURDY_CALL *detach)(void *, unsigned long long) = nullptr;
            int(STURDY_CALL *update_entity)(void *, unsigned long long, double, double, unsigned long long) = nullptr;
            bool ready = false;
        };
        Managed g_managed;
        std::string g_runtime_error;
        std::once_flag g_runtime_once;
        HostTable g_table{native_log, native_call, native_send, native_publish, native_subscribe, native_unsubscribe, native_set_result, native_set_error, native_result_size, native_result_copy};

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

        /// The newest `host/fxr/<version>/(lib)hostfxr` under any plausible .NET root.
        std::filesystem::path find_hostfxr(std::string &tried) {
            std::vector<std::filesystem::path> roots;
            if (const char *root = std::getenv("DOTNET_ROOT")) roots.emplace_back(root);
            if (const char *root = std::getenv("DOTNET_INSTALL_DIR")) roots.emplace_back(root);
            if (std::string{STURDY_DOTNET_ROOT}.size() != 0) roots.emplace_back(STURDY_DOTNET_ROOT);
            roots.emplace_back("/usr/share/dotnet");
            roots.emplace_back("/usr/lib/dotnet");
            roots.emplace_back("/usr/local/share/dotnet");
            roots.emplace_back("C:/Program Files/dotnet");
            if (const char *home = std::getenv("HOME")) roots.emplace_back(std::filesystem::path{home} / ".dotnet");
#if defined(_WIN32)
            const char *library = "hostfxr.dll";
#elif defined(__APPLE__)
            const char *library = "libhostfxr.dylib";
#else
            const char *library = "libhostfxr.so";
#endif
            auto version_key = [](const std::string &name) {
                std::vector<int> key;
                std::size_t start = 0;
                while (start <= name.size()) {
                    const auto dot = name.find_first_of(".-", start);
                    const std::string part = name.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
                    key.push_back(!part.empty() && std::all_of(part.begin(), part.end(), [](unsigned char c) { return std::isdigit(c); }) ? std::stoi(part) : -1);
                    if (dot == std::string::npos) break;
                    start = dot + 1;
                }
                return key;
            };
            for (const auto &root : roots) {
                tried += (tried.empty() ? "" : ", ") + root.string();
                std::error_code ignored;
                const auto fxr = root / "host" / "fxr";
                if (!std::filesystem::is_directory(fxr, ignored)) continue;
                std::filesystem::path best;
                std::vector<int> best_key;
                for (const auto &entry : std::filesystem::directory_iterator(fxr, ignored)) {
                    const auto candidate = entry.path() / library;
                    if (!std::filesystem::exists(candidate, ignored)) continue;
                    auto key = version_key(entry.path().filename().string());
                    if (best.empty() || key > best_key) {
                        best = candidate;
                        best_key = std::move(key);
                    }
                }
                if (!best.empty()) return best;
            }
            return {};
        }

        void create_runtime() {
            std::string tried;
            const auto fxr_path = find_hostfxr(tried);
            if (fxr_path.empty()) {
                g_runtime_error = "no .NET runtime found (set DOTNET_ROOT to the folder that contains host/fxr; looked in: " + tried + ")";
                return;
            }
            void *fxr = open_library(fxr_path);
            if (fxr == nullptr) {
                g_runtime_error = "could not open " + fxr_path.string();
                return;
            }
            auto initialize = reinterpret_cast<initialize_fn>(find_symbol(fxr, "hostfxr_initialize_for_runtime_config"));
            auto get_delegate = reinterpret_cast<get_delegate_fn>(find_symbol(fxr, "hostfxr_get_runtime_delegate"));
            auto close = reinterpret_cast<close_fn>(find_symbol(fxr, "hostfxr_close"));
            if (initialize == nullptr || get_delegate == nullptr || close == nullptr) {
                g_runtime_error = fxr_path.string() + " does not export the hosting functions";
                return;
            }
            std::filesystem::path runtime_dir = STURDY_DOTNET_RUNTIME_DIR;
            if (const char *override_path = std::getenv("STURDY_DOTNET_RUNTIME")) runtime_dir = override_path;
            const auto assembly = runtime_dir / "Sturdy.Script.dll";
            const auto config = runtime_dir / "Sturdy.Script.runtimeconfig.json";
            if (!std::filesystem::exists(assembly) || !std::filesystem::exists(config)) {
                g_runtime_error = "the engine's managed half (Sturdy.Script.dll and Sturdy.Script.runtimeconfig.json) was not found in '" + runtime_dir.string() + "' (set STURDY_DOTNET_RUNTIME)";
                return;
            }
            hostfxr_handle handle = nullptr;
            const auto config_text = native_text(config.string());
            if (const int status = initialize(config_text.c_str(), nullptr, &handle); status < 0 || handle == nullptr) {
                g_runtime_error = "hostfxr could not initialise the runtime (status " + std::to_string(status) + ") from " + config.string();
                if (handle != nullptr) close(handle);
                return;
            }
            void *delegate = nullptr;
            const int status = get_delegate(handle, kLoadAssemblyAndGetFunctionPointer, &delegate);
            close(handle);
            if (status != 0 || delegate == nullptr) {
                g_runtime_error = "hostfxr gave no assembly loader (status " + std::to_string(status) + ")";
                return;
            }
            auto load = reinterpret_cast<load_assembly_fn>(delegate);
            const auto assembly_text = native_text(assembly.string());
            const auto type_text = native_text("Sturdy.Script.Entry, Sturdy.Script");
            const auto resolve = [&](const char *method, void **out) {
                const auto method_text = native_text(method);
                return load(assembly_text.c_str(), type_text.c_str(), method_text.c_str(), kUnmanagedCallersOnly, nullptr, out) == 0 && *out != nullptr;
            };
            void *init = nullptr;
            bool ok = resolve("Init", &init);
            ok = ok && resolve("Create", reinterpret_cast<void **>(&g_managed.create)) && resolve("Release", reinterpret_cast<void **>(&g_managed.release)) &&
                 resolve("Start", reinterpret_cast<void **>(&g_managed.start)) && resolve("Update", reinterpret_cast<void **>(&g_managed.update)) &&
                 resolve("Stop", reinterpret_cast<void **>(&g_managed.stop)) && resolve("Call", reinterpret_cast<void **>(&g_managed.call)) &&
                 resolve("OnMessage", reinterpret_cast<void **>(&g_managed.on_message)) && resolve("SaveState", reinterpret_cast<void **>(&g_managed.save_state)) &&
                 resolve("RestoreState", reinterpret_cast<void **>(&g_managed.restore_state)) && resolve("SupportsEntities", reinterpret_cast<void **>(&g_managed.supports_entities)) &&
                 resolve("Attach", reinterpret_cast<void **>(&g_managed.attach)) && resolve("Detach", reinterpret_cast<void **>(&g_managed.detach)) &&
                 resolve("UpdateEntity", reinterpret_cast<void **>(&g_managed.update_entity));
            if (!ok) {
                g_runtime_error = "the entry points of Sturdy.Script.dll could not be resolved";
                return;
            }
            reinterpret_cast<int(STURDY_CALL *)(const HostTable *)>(init)(&g_table);
            g_managed.ready = true;
        }

        bool ensure_runtime(std::string &error) {
            std::call_once(g_runtime_once, create_runtime);
            if (!g_managed.ready) {
                error = g_runtime_error.empty() ? "the .NET runtime could not be started" : g_runtime_error;
                return false;
            }
            return true;
        }

        // ---------------------------------------------------------------------------------------------------------------------------------
        // A script
        // ---------------------------------------------------------------------------------------------------------------------------------
        class DotNetScript final : public Engine::ScriptInstance {
          public:
            explicit DotNetScript(std::string name) { context_.name = std::move(name); }

            ~DotNetScript() override {
                if (handle_ != nullptr) g_managed.release(handle_);
            }

            DotNetScript(const DotNetScript &) = delete;
            DotNetScript &operator=(const DotNetScript &) = delete;

            [[nodiscard]] Context &context() noexcept { return context_; }

            bool create(const std::string &assembly, const std::string &class_name, const std::vector<std::pair<std::string, std::string>> &options, std::string &error) {
                std::string flat;
                for (const auto &[key, value] : options) flat += key + '\0' + value + '\0';
                t_error.clear();
                if (g_managed.create(assembly.data(), assembly.size(), class_name.data(), class_name.size(), &context_, context_.name.data(), context_.name.size(), flat.data(), flat.size(), &handle_) != 0 || handle_ == nullptr) {
                    error = t_error.empty() ? "could not create the script" : t_error;
                    handle_ = nullptr;
                    return false;
                }
                return true;
            }

            Engine::GameLogicResult start(Engine::Engine &engine) override {
                context_.engine = &engine;
                t_error.clear();
                if (g_managed.start(handle_) != 0) return std::unexpected(Support::error(t_error));
                return {};
            }

            void update(Engine::Engine &, const Engine::ScriptTick &tick) override {
                t_error.clear();
                if (g_managed.update(handle_, tick.delta_seconds, tick.elapsed_seconds, tick.tick) != 0) throw std::runtime_error(t_error);
            }

            void stop(Engine::Engine &) noexcept override {
                t_error.clear();
                if (g_managed.stop(handle_) != 0) Foundation::log_warn("[script {}] stop failed: {}", context_.name, t_error);
                context_.engine = nullptr;
            }

            std::optional<Engine::ScriptBytes> save_state() override {
                t_error.clear();
                t_result.clear();
                const int status = g_managed.save_state(handle_);
                if (status < 0) {
                    Foundation::log_warn("[script {}] save_state failed: {}", context_.name, t_error);
                    return std::nullopt;
                }
                if (status == 0) return std::nullopt;
                return to_bytes(t_result);
            }

            bool restore_state(std::span<const std::byte> state) override {
                t_error.clear();
                const int status = g_managed.restore_state(handle_, reinterpret_cast<const char *>(state.data()), state.size());
                if (status < 0) Foundation::log_warn("[script {}] restore_state failed: {}", context_.name, t_error);
                return status == 1;
            }

            Engine::ScriptValue<Engine::ScriptBytes> call(std::string_view function, std::span<const std::byte> args) override {
                t_error.clear();
                t_result.clear();
                if (g_managed.call(handle_, function.data(), function.size(), reinterpret_cast<const char *>(args.data()), args.size()) != 0) return std::unexpected(Support::error(t_error));
                return to_bytes(t_result);
            }

            void on_message(const Engine::ScriptMessage &message) override {
                t_error.clear();
                if (g_managed.on_message(handle_, message.from.data(), message.from.size(), message.topic.data(), message.topic.size(), reinterpret_cast<const char *>(message.payload.data()),
                                         message.payload.size()) != 0) {
                    throw std::runtime_error(t_error);
                }
            }

            Engine::ScriptValue<void> attach(Engine::Engine &, Ecs::Entity entity, std::span<const std::byte> args) override {
                if (g_managed.supports_entities(handle_) != 1) return std::unexpected(Support::error("this script does not support entities (it overrides neither Attach nor UpdateEntity)"));
                t_error.clear();
                if (g_managed.attach(handle_, pack_entity(entity), reinterpret_cast<const char *>(args.data()), args.size()) != 0) return std::unexpected(Support::error(t_error));
                return {};
            }

            void detach(Engine::Engine &, Ecs::Entity entity) noexcept override {
                t_error.clear();
                if (g_managed.detach(handle_, pack_entity(entity)) != 0) Foundation::log_warn("[script {}] detach failed: {}", context_.name, t_error);
            }

            void update_entity(Engine::Engine &, Ecs::Entity entity, const Engine::ScriptTick &tick) override {
                t_error.clear();
                if (g_managed.update_entity(handle_, pack_entity(entity), tick.delta_seconds, tick.elapsed_seconds, tick.tick) != 0) throw std::runtime_error(t_error);
            }

          private:
            void *handle_ = nullptr;
            Context context_;
        };

        class DotNetLanguage final : public Engine::ScriptLanguage {
          public:
            [[nodiscard]] std::string name() const override { return "dotnet"; }
            [[nodiscard]] std::vector<std::string> extensions() const override { return {".dll"}; }

            [[nodiscard]] Engine::ScriptValue<std::unique_ptr<Engine::ScriptInstance>> load(const Engine::ScriptSource &source) override {
                std::string error;
                if (!ensure_runtime(error)) return std::unexpected(Support::error(error));
                std::string assembly = source.path, class_name;
                for (const auto &[key, value] : source.options) {
                    if (key == "assembly") assembly = value;
                    else if (key == "class") class_name = value;
                }
                if (assembly.empty() || class_name.empty()) return std::unexpected(Support::error("a .NET script needs the options 'assembly' (its .dll) and 'class' (the Sturdy.Script.IScript it loads)"));
                auto script = std::make_unique<DotNetScript>(source.name);
                if (!script->create(assembly, class_name, source.options, error)) return std::unexpected(Support::error(error));
                return std::unique_ptr<Engine::ScriptInstance>{std::move(script)};
            }
        };

    } // namespace

    bool register_dotnet(Engine::ScriptRegistry &registry) { return registry.add_language(std::make_shared<DotNetLanguage>()); }

} // namespace SFT::ScriptLanguages
