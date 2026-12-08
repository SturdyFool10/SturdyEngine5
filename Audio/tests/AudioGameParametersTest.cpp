// Game-state parameter mappings: named game values through curves onto buses, effects, voices, patches, graphs and callbacks.

#include <Audio/Effects.hpp>
#include <Audio/GameParameters.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Mixer.hpp>
#include <Audio/Patch.hpp>

#include <cmath>
#include <iostream>
#include <memory>
#include <string>

using namespace SFT::Audio;
using SFT::u32;

namespace {
    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }
    bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }
    // `string == "literal"` is ambiguous between UString and ustr; an exact match settles it.
    bool operator==(const SFT::UString &a, const char *b) { return a.cpp_string_view() == std::string_view{b}; }
} // namespace

int main() {
    // ---- curves ------------------------------------------------------------------------------------------------------------------------------
    {
        const auto line = ParameterCurve::linear(0.0f, 100.0f, 0.0f, 1.0f);
        check(near(line.evaluate(50.0f), 0.5f) && near(line.evaluate(-10.0f), 0.0f) && near(line.evaluate(500.0f), 1.0f), "a linear curve maps and clamps at its ends");
        const auto pitch = ParameterCurve::logarithmic(0.0f, 1.0f, 100.0f, 1600.0f);
        check(near(pitch.evaluate(0.5f), 400.0f, 0.5f), "a logarithmic curve is geometric between its ends (halfway is the geometric mean)");
        const auto steps = ParameterCurve::through({{0, 0}, {1, 10}, {2, 20}}, ParameterCurve::Interpolation::Step);
        check(near(steps.evaluate(1.9f), 10.0f) && near(steps.evaluate(2.0f), 20.0f), "a step curve holds each value until the next point");
        const auto smooth = ParameterCurve::through({{0, 0}, {1, 1}}, ParameterCurve::Interpolation::Smooth);
        check(near(smooth.evaluate(0.5f), 0.5f) && smooth.evaluate(0.1f) < 0.1f && smooth.evaluate(0.9f) > 0.9f, "a smooth curve eases in and out");
        const auto shaped = ParameterCurve::through({{0, 0}, {10, 1}, {100, 0.2f}});
        check(near(shaped.evaluate(55.0f), 0.6f, 1e-3f), "arbitrary points are joined piecewise (an engine-load curve that rises and then backs off)");
    }

    // ---- values -------------------------------------------------------------------------------------------------------------------------------
    AudioEngineConfig config;
    config.block_frames = 256;
    config.mix_threads = 0;
    config.outputs = {OutputDesc{OutputDesc::Kind::Speakers, "main", SpeakerLayout::stereo()}};
    AudioEngine engine(config);
    GameParameters game(&engine);
    const GameParameterId speed = game.define("speed", 0.0f, 200.0f, 0.0f);
    check(game.define("speed") == speed && game.parameter_count() == 1, "defining a name again finds it");
    check(game.set(speed, 500.0f) && near(game.get(speed), 200.0f), "values are clamped to the range");
    check(game.set("speed", 50.0f) && near(game.get(speed), 50.0f) && !game.set("nope", 1.0f) && !game.set(speed, std::nanf("")), "set by name; unknown names and NaN are refused");
    check(game.find("speed") == speed && game.find("nothing") == no_game_parameter, "find");

    // ---- bus volume and an effect on a bus ---------------------------------------------------------------------------------------------------
    const BusId engine_bus = engine.add_bus(primary_output, "engine");
    EffectSpec filter(EffectKind::Filter);
    check(engine.add_effect(engine_bus, filter), "an effect on the bus");
    const BindingId volume = game.bind_bus_volume(speed, engine_bus, ParameterCurve::linear(0.0f, 200.0f, 0.2f, 1.0f));
    const BindingId cutoff = game.bind_bus_effect(speed, engine_bus, 0, "frequency", ParameterCurve::logarithmic(0.0f, 200.0f, 500.0f, 8000.0f));
    check(volume != 0 && cutoff != 0 && game.binding_count() == 2, "bindings are made");
    check(game.bind_bus_volume(no_game_parameter, engine_bus, ParameterCurve{}) == 0, "an unknown parameter is refused");
    game.set(speed, 100.0f);
    game.update(0.016f);
    auto bus = engine.describe_bus(engine_bus);
    check(bus && near(bus->volume, 0.6f, 0.01f), "the bus volume follows the speed through its curve");
    float frequency = 0.0f;
    if (bus) for (const ParameterState &p : bus->effects[0].parameters) if (p.name == "frequency") frequency = p.value;
    check(near(frequency, std::sqrt(500.0f * 8000.0f), 20.0f), "and the filter's frequency follows it geometrically");
    game.set(speed, 200.0f);
    game.update(0.016f);
    bus = engine.describe_bus(engine_bus);
    check(bus && near(bus->volume, 1.0f, 0.01f), "the next update applies the new value");
    check(game.unbind(volume) && !game.unbind(volume) && game.binding_count() == 1, "a binding can be removed");

    // ---- smoothing ---------------------------------------------------------------------------------------------------------------------------------
    {
        const GameParameterId slow = game.define("danger", 0.0f, 1.0f, 0.0f);
        float applied = -1.0f;
        game.bind_callback(slow, [&](float v) { applied = v; }, ParameterCurve::linear(0, 1, 0, 100), 0.5f, "danger meter");
        game.update(0.016f);
        check(near(applied, 0.0f), "a smoothed binding starts at the current value");
        game.set(slow, 1.0f);
        game.update(0.1f);
        check(applied > 10.0f && applied < 30.0f, "then approaches the target over its time constant (0.1 s of a 0.5 s constant: ~18%)");
        for (int i = 0; i < 100; ++i) game.update(0.1f);
        check(near(applied, 100.0f, 0.5f), "and arrives");
    }

    // ---- a patch and a graph ---------------------------------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto rpm = b.param("rpm", 800.0f, 500.0f, 7000.0f);
        auto patch = std::make_shared<PatchSource>(b.build(b.oscillator(Waveform::Saw, b.scale(rpm, 1.0f / 30.0f))), 48000);
        const GameParameterId revs = game.define("revs", 0.0f, 1.0f, 0.0f);
        check(game.bind_patch(revs, patch, "rpm", ParameterCurve::linear(0.0f, 1.0f, 800.0f, 6000.0f)) != 0, "a patch control is bound");
        check(game.bind_patch(revs, patch, "no_such_control", ParameterCurve{}) == 0, "an unknown control is refused");
        game.set(revs, 0.5f);
        game.update(0.016f);
        check(near(patch->param_value(0), 3400.0f, 1.0f), "the patch's control follows the game value");

        auto graph = std::make_shared<DspGraph>();
        const NodeId in = graph->add_input(1), out = graph->add_output(1);
        auto gain = make_effect(EffectSpec(EffectKind::GainPan));
        const NodeId trim = graph->add_effect(std::move(*gain), 1, "trim");
        (void)graph->connect(in, trim);
        (void)graph->connect(trim, out);
        (void)graph->compile();
        const GameParameterId wind = game.define("wind", 0.0f, 1.0f, 0.0f);
        check(game.bind_graph(wind, graph, "trim.gain", ParameterCurve::linear(0.0f, 1.0f, -24.0f, 0.0f)) != 0, "a graph parameter is bound");
        game.set(wind, 0.5f);
        game.update(0.016f);
        check(near(graph->parameter(graph->find_parameter("trim.gain")), -12.0f, 0.01f), "and follows it");
    }

    // ---- a voice's pitch, and the binding going away with the voice ---------------------------------------------------------------------------------------------
    {
        PlayParams p;
        p.source = std::make_shared<CallbackSource>(1, 48000, [](AudioBuffer &out, u32 frames) {
            for (u32 i = 0; i < frames; ++i) out.data(0)[i] = 0.1f;
            return frames;
        });
        p.spatial = false;
        const VoiceId voice = engine.play(std::move(p));
        const GameParameterId doppler = game.define("closing_speed", -50.0f, 50.0f, 0.0f);
        const u32 before = game.binding_count();
        check(game.bind_voice_pitch(doppler, voice, ParameterCurve::linear(-50.0f, 50.0f, 0.5f, 2.0f)) != 0, "a voice's pitch is bound");
        game.set(doppler, 50.0f);
        game.update(0.016f);
        for (int i = 0; i < 4; ++i) engine.render_block();
        const auto described = engine.describe_voice(voice);
        check(described && near(described->pitch, 2.0f, 0.01f), "the voice's pitch follows");
        engine.stop(voice);
        for (int i = 0; i < 4; ++i) engine.render_block();
        (void)engine.pump();
        game.update(0.016f);
        check(game.binding_count() == before, "the binding drops itself when the voice is gone");
    }

    // ---- description -----------------------------------------------------------------------------------------------------------------------------------------
    {
        const auto info = game.describe();
        check(info.size() >= 3 && !info.front().bindings.empty() && info.front().name == "speed", "the mappings can be listed");
        const std::string json = to_json(info.front());
        check(json.front() == '{' && json.back() == '}' && json.find("\"curve\":{\"interpolation\":\"logarithmic\"") != std::string::npos &&
                  json.find("bus 1 effect 0") != std::string::npos,
              "with their curves, targets and last output, as JSON");
    }

    if (failures == 0) {
        std::cout << "AudioGameParametersTest: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
