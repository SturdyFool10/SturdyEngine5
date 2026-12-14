// Scripts as behaviours: one loaded script, many entities. Attach and detach, the per-entity update, dead entities being detached by the host, refusal,
// the script going away, and entities carrying over a hot reload. Pure CPU: a toy language stands in for Lua or JavaScript.

#include <Engine/Script.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace SFT;
using namespace SFT::Engine;
using EngineT = SFT::Engine::Engine;

namespace {

    struct Marker {
        int value = 0;
    };

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    std::vector<std::string> g_log;
    bool log_has(const std::string &line) {
        for (const auto &l : g_log) {
            if (l == line) return true;
        }
        return false;
    }
    int log_count(const std::string &line) {
        int n = 0;
        for (const auto &l : g_log) n += l == line;
        return n;
    }
    std::string id(Ecs::Entity e) { return std::to_string(e.index) + ":" + std::to_string(e.generation); }
    ScriptBytes bytes(std::string_view text) {
        ScriptBytes out(text.size());
        if (!text.empty()) std::memcpy(out.data(), text.data(), text.size());
        return out;
    }
    std::string text(std::span<const std::byte> data) { return std::string(reinterpret_cast<const char *>(data.data()), data.size()); }

    class BehaviourScript final : public ScriptInstance {
      public:
        explicit BehaviourScript(std::string version) : version_(std::move(version)) {}
        GameLogicResult start(EngineT &) override { return {}; }
        void stop(EngineT &) noexcept override { g_log.push_back(version_ + " stop"); }
        ScriptValue<void> attach(EngineT &, Ecs::Entity entity, std::span<const std::byte> args) override {
            if (text(args) == "refuse") return std::unexpected(GameLogicError{UString{"behaviour refuses this entity"}});
            g_log.push_back(version_ + " attach " + id(entity) + " args=" + text(args));
            return {};
        }
        void detach(EngineT &, Ecs::Entity entity) noexcept override { g_log.push_back(version_ + " detach " + id(entity)); }
        void update_entity(EngineT &, Ecs::Entity entity, const ScriptTick &tick) override {
            g_log.push_back(version_ + " update " + id(entity) + " tick" + std::to_string(tick.tick));
        }

      private:
        std::string version_;
    };

    class PlainScript final : public ScriptInstance {
      public:
        GameLogicResult start(EngineT &) override { return {}; }
    };

    class Language final : public ScriptLanguage {
      public:
        std::string name() const override { return "entity-toy"; }
        ScriptValue<std::unique_ptr<ScriptInstance>> load(const ScriptSource &source) override {
            const std::string code = text(source.code);
            if (code == "plain") return std::make_unique<PlainScript>();
            return std::make_unique<BehaviourScript>(code);
        }
    };

    ScriptSource source(std::string name, std::string code) {
        ScriptSource s;
        s.name = std::move(name);
        s.language = "entity-toy";
        s.code = bytes(code);
        return s;
    }

} // namespace

SFT_ECS_COMPONENT(Marker, "test.script_entity.marker");

int main() {
    check(ScriptRegistry::global().add_language(std::make_shared<Language>()), "register the toy language");
    EngineT engine;
    CompositeGameLogic game;
    check(game.add("goblin", make_script_module(source("goblin", "v1"))).has_value() && game.add("plain", make_script_module(source("plain", "plain"))).has_value(), "add the scripts");
    check(game.on_engine_initialized(engine).has_value(), "the game starts");
    ScriptHost &host = *ScriptHost::find(engine);
    auto &world = engine.ecs_world();
    const Ecs::Entity a = world.spawn(Marker{});
    const Ecs::Entity b = world.spawn(Marker{});

    // ---- attach and update ----
    check(host.attach(engine, "goblin", a, bytes("sword")).has_value(), "attach an entity");
    check(host.attach(engine, "goblin", b).has_value(), "attach another");
    check(log_has("v1 attach " + id(a) + " args=sword") && log_has("v1 attach " + id(b) + " args="), "the script saw both, with their arguments");
    check(!host.attach(engine, "goblin", a).has_value(), "attaching twice is refused");
    check(!host.attach(engine, "ghost", a).has_value(), "an unknown script is refused");
    check(!host.attach(engine, "plain", a).has_value(), "a script that does not override attach says it does not support entities");
    auto refused = host.attach(engine, "goblin", world.spawn(Marker{}), bytes("refuse"));
    check(!refused && std::string_view{refused.error().message}.find("refuses") != std::string_view::npos && host.attached("goblin").size() == 2, "a script can refuse an entity, and nothing is attached");
    check(host.attached("goblin").size() == 2 && host.attached("goblin")[0] == a, "attached() lists them in order");
    check(host.scripts_of(a) == std::vector<std::string>{"goblin"} && host.scripts_of(Ecs::Entity{}).empty(), "scripts_of(entity)");

    g_log.clear();
    engine.update(0.016);
    check(log_count("v1 update " + id(a) + " tick1") == 1 && log_count("v1 update " + id(b) + " tick1") == 1, "every attached entity is updated once per update");

    // ---- detach ----
    g_log.clear();
    check(host.detach(engine, "goblin", b) && log_has("v1 detach " + id(b)), "detach tells the script");
    check(!host.detach(engine, "goblin", b), "detaching again reports it was not attached");
    engine.update(0.016);
    check(log_has("v1 update " + id(a) + " tick2") && !log_has("v1 update " + id(b) + " tick2"), "a detached entity is no longer updated");

    // ---- a dead entity is detached by the host ----
    g_log.clear();
    world.destroy(a);
    engine.update(0.016);
    check(log_has("v1 detach " + id(a)) && !log_has("v1 update " + id(a) + " tick3") && host.attached("goblin").empty(), "a destroyed entity is detached before the script would see it");
    check(!host.attach(engine, "goblin", a).has_value(), "a dead entity cannot be attached");

    // ---- carrying entities over a reload ----
    const Ecs::Entity c = world.spawn(Marker{});
    const Ecs::Entity d = world.spawn(Marker{});
    check(host.attach(engine, "goblin", c, bytes("axe")).has_value() && host.attach(engine, "goblin", d, bytes("bow")).has_value(), "attach two more");
    g_log.clear();
    bool reloaded = false;
    host.request_reload(engine, source("goblin", "v2"), [&](GameLogicResult r) { reloaded = r.has_value(); });
    world.destroy(d); // dies while the reload is pending
    engine.update(0.016);
    check(reloaded, "the reload succeeded");
    check(log_has("v1 detach " + id(c)) && log_has("v2 attach " + id(c) + " args=axe"), "the entity moved from the old version to the new one, with its arguments");
    check(!log_has("v2 attach " + id(d) + " args=bow"), "an entity that died during the reload is not carried over");
    check(host.attached("goblin").size() == 1, "one entity remains attached");
    g_log.clear();
    engine.update(0.016);
    check(log_has("v2 update " + id(c) + " tick5") || log_count("v2 update " + id(c) + " tick5") + log_count("v2 update " + id(c) + " tick6") >= 1, "the new version updates it");

    // ---- unloading detaches everything ----
    g_log.clear();
    game.request_unload(engine, "goblin");
    engine.update(0.016);
    check(log_has("v2 detach " + id(c)) && log_has("v2 stop"), "unloading a script detaches its entities, then stops it");
    game.on_shutdown(engine);

    if (failures == 0) std::printf("ScriptEntityTest passed\n");
    return failures == 0 ? 0 : 1;
}
