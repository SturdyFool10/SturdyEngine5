// Lua 5.4 as a script language. One Lua state per script, created when the script loads and closed when it is destroyed; a program that never
// registers Lua never links this file (see ScriptLanguages.hpp).

#include <ScriptLanguages/ScriptLanguages.hpp>
#include <ScriptLanguages/Support.hpp>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include <Foundation/Value.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace SFT::ScriptLanguages {

    namespace {

        using namespace Support;

        constexpr const char *kContextKey = "sturdy.script.context";

        Context *context_of(lua_State *L) {
            lua_getfield(L, LUA_REGISTRYINDEX, kContextKey);
            auto *context = static_cast<Context *>(lua_touserdata(L, -1));
            lua_pop(L, 1);
            return context;
        }

        std::string_view lua_view(lua_State *L, int index) {
            std::size_t length = 0;
            const char *data = luaL_checklstring(L, index, &length);
            return std::string_view{data, length};
        }

        std::span<const std::byte> as_span(std::string_view text) { return {reinterpret_cast<const std::byte *>(text.data()), text.size()}; }

        // host.log(level, text)
        int host_log(lua_State *L) {
            log(*context_of(L), lua_view(L, 1), std::string{lua_view(L, 2)});
            return 0;
        }

        // host.call(function, payload) -> string | nil, message
        int host_call(lua_State *L) {
            const std::string_view function = lua_view(L, 1);
            const std::string_view payload = lua_gettop(L) >= 2 ? lua_view(L, 2) : std::string_view{};
            auto result = call(function, as_span(payload));
            if (!result) {
                lua_pushnil(L);
                lua_pushstring(L, message_of(result.error()).c_str());
                return 2;
            }
            lua_pushlstring(L, reinterpret_cast<const char *>(result->data()), result->size());
            return 1;
        }

        // host.send(script, topic, payload) -> boolean
        int host_send(lua_State *L) {
            const std::string_view payload = lua_gettop(L) >= 3 ? lua_view(L, 3) : std::string_view{};
            lua_pushboolean(L, send(*context_of(L), lua_view(L, 1), lua_view(L, 2), as_span(payload)));
            return 1;
        }

        // host.publish(topic, payload) -> number of receivers
        int host_publish(lua_State *L) {
            const std::string_view payload = lua_gettop(L) >= 2 ? lua_view(L, 2) : std::string_view{};
            lua_pushinteger(L, static_cast<lua_Integer>(publish(*context_of(L), lua_view(L, 1), as_span(payload))));
            return 1;
        }

        int host_subscribe(lua_State *L) {
            lua_pushboolean(L, subscribe(*context_of(L), lua_view(L, 1)));
            return 1;
        }

        int host_unsubscribe(lua_State *L) {
            lua_pushboolean(L, unsubscribe(*context_of(L), lua_view(L, 1)));
            return 1;
        }

        // ---- the universal Value (Foundation/Value.hpp) as Lua values: `value.encode(x)`, `value.decode(bytes)`, `value.null`, `value.array(t)` ----
        // nil/boolean/integer/float/string map as themselves (a string that is not valid UTF-8 becomes *bytes*); a table whose keys are 1..n is an array, any other
        // table a map with string keys; `value.null` stands for nil inside an array (a Lua table cannot hold nil). Decoded arrays carry a marker metatable so
        // an empty one encodes back as an array; `value.array(t)` marks a table of your own the same way.
        constexpr const char *kArrayMeta = "sturdy.value.array";
        constexpr const char *kNullKey = "sturdy.value.null";
        char g_null_sentinel = 0; // its address is the one value `value.null` ever is

        std::optional<Foundation::Value> from_lua(lua_State *L, int index, int depth, std::string &problem) {
            if (depth > static_cast<int>(Foundation::Value::max_depth)) {
                problem = "value is nested deeper than 64";
                return std::nullopt;
            }
            index = lua_absindex(L, index);
            switch (lua_type(L, index)) {
            case LUA_TNIL:
                return Foundation::Value{};
            case LUA_TBOOLEAN:
                return Foundation::Value{lua_toboolean(L, index) != 0};
            case LUA_TNUMBER:
                if (lua_isinteger(L, index)) return Foundation::Value{static_cast<long long>(lua_tointeger(L, index))};
                return Foundation::Value{static_cast<double>(lua_tonumber(L, index))};
            case LUA_TSTRING: {
                std::size_t length = 0;
                const char *data = lua_tolstring(L, index, &length);
                const std::string_view text{data, length};
                if (Foundation::Value::valid_utf8(text)) return Foundation::Value{text};
                return Foundation::Value{Foundation::ValueBytes{std::vector<Foundation::u8>(reinterpret_cast<const Foundation::u8 *>(data), reinterpret_cast<const Foundation::u8 *>(data) + length)}};
            }
            case LUA_TLIGHTUSERDATA: {
                lua_getfield(L, LUA_REGISTRYINDEX, kNullKey);
                const bool is_null = lua_rawequal(L, -1, index) != 0;
                lua_pop(L, 1);
                if (is_null) return Foundation::Value{};
                problem = "cannot encode a userdata";
                return std::nullopt;
            }
            case LUA_TTABLE: {
                bool marked = false;
                if (lua_getmetatable(L, index)) {
                    luaL_getmetatable(L, kArrayMeta);
                    marked = lua_rawequal(L, -1, -2) != 0;
                    lua_pop(L, 2);
                }
                const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, index));
                lua_Integer pairs = 0;
                bool all_integer_keys = true;
                lua_pushnil(L);
                while (lua_next(L, index) != 0) {
                    ++pairs;
                    if (!(lua_isinteger(L, -2) && lua_tointeger(L, -2) >= 1 && lua_tointeger(L, -2) <= n)) all_integer_keys = false;
                    lua_pop(L, 1);
                }
                if (marked || (n > 0 && pairs == n && all_integer_keys)) {
                    Foundation::Value out = Foundation::Value::array();
                    for (lua_Integer i = 1; i <= n; ++i) {
                        lua_rawgeti(L, index, i);
                        auto item = from_lua(L, -1, depth + 1, problem);
                        lua_pop(L, 1);
                        if (!item) return std::nullopt;
                        out.push(std::move(*item));
                    }
                    return out;
                }
                Foundation::Value out = Foundation::Value::map();
                lua_pushnil(L);
                while (lua_next(L, index) != 0) {
                    if (lua_type(L, -2) != LUA_TSTRING) {
                        lua_pop(L, 2);
                        problem = "a map key is not a string";
                        return std::nullopt;
                    }
                    std::size_t key_length = 0;
                    const char *key = lua_tolstring(L, -2, &key_length);
                    if (!Foundation::Value::valid_utf8(std::string_view{key, key_length})) {
                        lua_pop(L, 2);
                        problem = "a map key is not valid UTF-8";
                        return std::nullopt;
                    }
                    auto item = from_lua(L, -1, depth + 1, problem);
                    if (!item) {
                        lua_pop(L, 2);
                        return std::nullopt;
                    }
                    out.set(std::string{key, key_length}, std::move(*item));
                    lua_pop(L, 1);
                }
                return out;
            }
            default:
                problem = std::string{"cannot encode a Lua "} + luaL_typename(L, index);
                return std::nullopt;
            }
        }

        void to_lua(lua_State *L, const Foundation::Value &value) {
            using Foundation::ValueKind;
            switch (value.kind()) {
            case ValueKind::Nil:
                lua_getfield(L, LUA_REGISTRYINDEX, kNullKey);
                break;
            case ValueKind::Bool:
                lua_pushboolean(L, *value.as_bool());
                break;
            case ValueKind::Int:
                lua_pushinteger(L, static_cast<lua_Integer>(*value.as_int()));
                break;
            case ValueKind::Float:
                lua_pushnumber(L, *value.as_float());
                break;
            case ValueKind::String:
                lua_pushlstring(L, value.as_string()->data(), value.as_string()->size());
                break;
            case ValueKind::Bytes:
                lua_pushlstring(L, reinterpret_cast<const char *>(value.as_bytes()->data.data()), value.as_bytes()->data.size());
                break;
            case ValueKind::Array: {
                lua_createtable(L, static_cast<int>(value.as_array()->size()), 0);
                lua_Integer i = 1;
                for (const Foundation::Value &item : *value.as_array()) {
                    to_lua(L, item);
                    lua_rawseti(L, -2, i++);
                }
                luaL_getmetatable(L, kArrayMeta);
                lua_setmetatable(L, -2);
                break;
            }
            case ValueKind::Map:
                lua_createtable(L, 0, static_cast<int>(value.as_map()->size()));
                for (const auto &[key, item] : *value.as_map()) {
                    to_lua(L, item);
                    lua_setfield(L, -2, key.c_str());
                }
                break;
            }
        }

        // value.encode(x) -> string | nil, message
        int value_encode(lua_State *L) {
            std::string problem;
            auto value = from_lua(L, 1, 0, problem);
            if (!value) {
                lua_pushnil(L);
                lua_pushstring(L, problem.c_str());
                return 2;
            }
            auto bytes = value->encode();
            if (!bytes) {
                lua_pushnil(L);
                lua_pushstring(L, bytes.error().message.c_str());
                return 2;
            }
            lua_pushlstring(L, reinterpret_cast<const char *>(bytes->data()), bytes->size());
            return 1;
        }

        // value.decode(string) -> value | nil, message   (a Lua nil result is `value.null`; use `value.is_null(v)`)
        int value_decode(lua_State *L) {
            const std::string_view text = lua_view(L, 1);
            auto value = Foundation::Value::decode(std::span<const Foundation::u8>{reinterpret_cast<const Foundation::u8 *>(text.data()), text.size()});
            if (!value) {
                lua_pushnil(L);
                lua_pushstring(L, (value.error().message + " (at byte " + std::to_string(value.error().offset) + ")").c_str());
                return 2;
            }
            to_lua(L, *value);
            return 1;
        }

        // value.array(t) -> t, marked as an array even when empty
        int value_array(lua_State *L) {
            if (lua_gettop(L) == 0 || lua_isnil(L, 1)) lua_newtable(L);
            luaL_checktype(L, 1, LUA_TTABLE);
            lua_settop(L, 1);
            luaL_getmetatable(L, kArrayMeta);
            lua_setmetatable(L, 1);
            return 1;
        }

        int value_is_null(lua_State *L) {
            lua_getfield(L, LUA_REGISTRYINDEX, kNullKey);
            lua_pushboolean(L, lua_rawequal(L, 1, -1));
            return 1;
        }

        void open_value(lua_State *L) {
            luaL_newmetatable(L, kArrayMeta);
            lua_pop(L, 1);
            lua_pushlightuserdata(L, &g_null_sentinel);
            lua_setfield(L, LUA_REGISTRYINDEX, kNullKey);
            static constexpr luaL_Reg functions[] = {{"encode", value_encode}, {"decode", value_decode}, {"array", value_array}, {"is_null", value_is_null}, {nullptr, nullptr}};
            lua_newtable(L);
            luaL_setfuncs(L, functions, 0);
            lua_getfield(L, LUA_REGISTRYINDEX, kNullKey);
            lua_setfield(L, -2, "null");
            lua_setglobal(L, "value");
        }

        /// Message handler for lua_pcall: turns an error into text with a traceback.
        int with_traceback(lua_State *L) {
            const char *message = lua_tostring(L, 1);
            luaL_traceback(L, L, message != nullptr ? message : "(error object is not a string)", 1);
            return 1;
        }

        class LuaScript final : public Engine::ScriptInstance {
          public:
            LuaScript(std::string name, lua_State *state) : state_(state) { context_.name = std::move(name); }

            ~LuaScript() override {
                if (state_ != nullptr) lua_close(state_);
            }

            LuaScript(const LuaScript &) = delete;
            LuaScript &operator=(const LuaScript &) = delete;

            [[nodiscard]] lua_State *state() const noexcept { return state_; }
            Context &context() noexcept { return context_; }

            Engine::GameLogicResult start(Engine::Engine &engine) override {
                context_.engine = &engine;
                std::string failure;
                if (!invoke("start", 0, failure)) return std::unexpected(Support::error(failure));
                return {};
            }

            void update(Engine::Engine &, const Engine::ScriptTick &tick) override {
                if (!has_function("update")) return;
                lua_getglobal(state_, "update");
                lua_pushnumber(state_, tick.delta_seconds);
                lua_pushnumber(state_, tick.elapsed_seconds);
                lua_pushinteger(state_, static_cast<lua_Integer>(tick.tick));
                std::string failure;
                if (!pcall(3, 0, failure)) throw std::runtime_error(failure);
            }

            void stop(Engine::Engine &) noexcept override {
                std::string failure;
                try {
                    (void)invoke("stop", 0, failure);
                } catch (...) {
                }
                if (!failure.empty()) Foundation::log_warn("[script {}] stop failed: {}", context_.name, failure);
                context_.engine = nullptr;
            }

            std::optional<Engine::ScriptBytes> save_state() override {
                if (!has_function("save_state")) return std::nullopt;
                lua_getglobal(state_, "save_state");
                std::string failure;
                if (!pcall(0, 1, failure)) {
                    Foundation::log_warn("[script {}] save_state failed: {}", context_.name, failure);
                    return std::nullopt;
                }
                auto bytes = take_result();
                return bytes;
            }

            bool restore_state(std::span<const std::byte> state) override {
                if (!has_function("restore_state")) return true;
                lua_getglobal(state_, "restore_state");
                lua_pushlstring(state_, reinterpret_cast<const char *>(state.data()), state.size());
                std::string failure;
                if (!pcall(1, 0, failure)) {
                    Foundation::log_warn("[script {}] restore_state failed: {}", context_.name, failure);
                    return false;
                }
                return true;
            }

            Engine::ScriptValue<Engine::ScriptBytes> call(std::string_view function, std::span<const std::byte> args) override {
                const std::string name{function};
                if (!has_function(name.c_str())) return std::unexpected(Support::error("no function '" + name + "'"));
                lua_getglobal(state_, name.c_str());
                lua_pushlstring(state_, reinterpret_cast<const char *>(args.data()), args.size());
                std::string failure;
                if (!pcall(1, 1, failure)) return std::unexpected(Support::error(failure));
                return take_result();
            }

            // Per-entity use. The entity is one integer (`Support::pack_entity`). A script supports entities when it defines `attach` or `update_entity`;
            // `attach(entity, args)` refuses by returning `false` (and, optionally, a reason as the second value) or by raising an error.
            Engine::ScriptValue<void> attach(Engine::Engine &, Ecs::Entity entity, std::span<const std::byte> args) override {
                if (!has_function("attach") && !has_function("update_entity")) return Engine::ScriptInstance::attach(*context_.engine, entity, args);
                if (!has_function("attach")) return {};
                lua_getglobal(state_, "attach");
                lua_pushinteger(state_, static_cast<lua_Integer>(Support::pack_entity(entity)));
                lua_pushlstring(state_, reinterpret_cast<const char *>(args.data()), args.size());
                std::string failure;
                if (!pcall(2, 2, failure)) return std::unexpected(Support::error(failure));
                const bool refused = lua_isboolean(state_, -2) && !lua_toboolean(state_, -2);
                std::string reason = lua_isstring(state_, -1) ? lua_tostring(state_, -1) : "the script's attach returned false";
                lua_pop(state_, 2);
                if (refused) return std::unexpected(Support::error(reason));
                return {};
            }

            void detach(Engine::Engine &, Ecs::Entity entity) noexcept override {
                if (!has_function("detach")) return;
                lua_getglobal(state_, "detach");
                lua_pushinteger(state_, static_cast<lua_Integer>(Support::pack_entity(entity)));
                std::string failure;
                if (!pcall(1, 0, failure)) Foundation::log_warn("[script {}] detach failed: {}", context_.name, failure);
            }

            void update_entity(Engine::Engine &, Ecs::Entity entity, const Engine::ScriptTick &tick) override {
                if (!has_function("update_entity")) return;
                lua_getglobal(state_, "update_entity");
                lua_pushinteger(state_, static_cast<lua_Integer>(Support::pack_entity(entity)));
                lua_pushnumber(state_, tick.delta_seconds);
                lua_pushnumber(state_, tick.elapsed_seconds);
                lua_pushinteger(state_, static_cast<lua_Integer>(tick.tick));
                std::string failure;
                if (!pcall(4, 0, failure)) throw std::runtime_error(failure);
            }

            void on_message(const Engine::ScriptMessage &message) override {
                if (!has_function("on_message")) return;
                lua_getglobal(state_, "on_message");
                lua_pushlstring(state_, message.from.data(), message.from.size());
                lua_pushlstring(state_, message.topic.data(), message.topic.size());
                lua_pushlstring(state_, reinterpret_cast<const char *>(message.payload.data()), message.payload.size());
                std::string failure;
                if (!pcall(3, 0, failure)) throw std::runtime_error(failure);
            }

          private:
            bool has_function(const char *name) {
                lua_getglobal(state_, name);
                const bool is_function = lua_isfunction(state_, -1);
                lua_pop(state_, 1);
                return is_function;
            }

            /// Calls the global `name` with no arguments if it exists (a missing optional callback is fine).
            bool invoke(const char *name, int arguments, std::string &failure) {
                if (!has_function(name)) return true;
                lua_getglobal(state_, name);
                return pcall(arguments, 0, failure);
            }

            /// Calls the function and its `arguments` already on the stack, with a traceback handler under them.
            bool pcall(int arguments, int results, std::string &failure) {
                const int function_index = lua_gettop(state_) - arguments;
                lua_pushcfunction(state_, with_traceback);
                lua_insert(state_, function_index);
                const int status = lua_pcall(state_, arguments, results, function_index);
                lua_remove(state_, function_index);
                if (status != LUA_OK) {
                    const char *message = lua_tostring(state_, -1);
                    failure = message != nullptr ? message : "unknown Lua error";
                    lua_pop(state_, 1);
                    return false;
                }
                return true;
            }

            /// Pops the one result of a call: a string becomes the bytes, nil/none an empty reply, anything else is converted with tostring.
            Engine::ScriptBytes take_result() {
                std::size_t length = 0;
                const char *data = nullptr;
                if (lua_isnil(state_, -1)) {
                    lua_pop(state_, 1);
                    return {};
                }
                data = luaL_tolstring(state_, -1, &length);
                auto bytes = to_bytes(std::string_view{data, length});
                lua_pop(state_, 2);
                return bytes;
            }

            lua_State *state_ = nullptr;
            Context context_;
        };

        class LuaLanguage final : public Engine::ScriptLanguage {
          public:
            [[nodiscard]] std::string name() const override { return "lua"; }
            [[nodiscard]] std::vector<std::string> extensions() const override { return {".lua"}; }

            [[nodiscard]] Engine::ScriptValue<std::unique_ptr<Engine::ScriptInstance>> load(const Engine::ScriptSource &source) override {
                lua_State *state = luaL_newstate();
                if (state == nullptr) return std::unexpected(Support::error("could not create a Lua state"));
                auto script = std::make_unique<LuaScript>(source.name, state);
                luaL_openlibs(state);

                lua_pushlightuserdata(state, &script->context());
                lua_setfield(state, LUA_REGISTRYINDEX, kContextKey);

                static constexpr luaL_Reg functions[] = {
                    {"log", host_log}, {"call", host_call}, {"send", host_send}, {"publish", host_publish},
                    {"subscribe", host_subscribe}, {"unsubscribe", host_unsubscribe}, {nullptr, nullptr},
                };
                lua_newtable(state);
                luaL_setfuncs(state, functions, 0);
                lua_pushlstring(state, source.name.data(), source.name.size());
                lua_setfield(state, -2, "name");
                lua_setglobal(state, "host");
                open_value(state);

                const std::string chunk_name = "@" + (source.path.empty() ? source.name : source.path);
                if (luaL_loadbufferx(state, reinterpret_cast<const char *>(source.code.data()), source.code.size(), chunk_name.c_str(), "t") != LUA_OK) {
                    return std::unexpected(Support::error(lua_tostring(state, -1)));
                }
                lua_pushcfunction(state, with_traceback);
                lua_insert(state, -2);
                if (lua_pcall(state, 0, 0, -2) != LUA_OK) {
                    return std::unexpected(Support::error(lua_tostring(state, -1)));
                }
                lua_pop(state, 1);
                return std::unique_ptr<Engine::ScriptInstance>{std::move(script)};
            }
        };

    } // namespace

    bool register_lua(Engine::ScriptRegistry &registry) { return registry.add_language(std::make_shared<LuaLanguage>()); }

} // namespace SFT::ScriptLanguages
