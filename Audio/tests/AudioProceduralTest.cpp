// The procedural sound nodes: generators, modulators, envelopes, shapers, resonators, waveguides, modal and granular synthesis. Each is measured,
// not just run: a spectrum slope, a pitch, a range, a decay.

#include <Audio/AudioData.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Patch.hpp>
#include <Audio/Source.hpp>

#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <set>
#include <vector>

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
    constexpr u32 rate = 48000;

    std::vector<float> render(const std::shared_ptr<const PatchDef> &def, u32 frames, PatchSource **keep = nullptr) {
        static std::vector<std::unique_ptr<PatchSource>> alive;
        auto source = std::make_unique<PatchSource>(def, rate);
        std::vector<float> out;
        AudioBuffer buffer(1, 512);
        while (out.size() < frames) {
            const u32 n = source->read(buffer, 512);
            out.insert(out.end(), buffer.data(0), buffer.data(0) + n);
        }
        out.resize(frames);
        if (keep != nullptr) *keep = source.get();
        alive.push_back(std::move(source));
        return out;
    }

    double rms(const std::vector<float> &x, size_t from = 0, size_t to = ~size_t{0}) {
        to = std::min(to, x.size());
        double sum = 0.0;
        for (size_t i = from; i < to; ++i) sum += static_cast<double>(x[i]) * x[i];
        return std::sqrt(sum / static_cast<double>(std::max<size_t>(to - from, 1)));
    }

    double amplitude_at(const std::vector<float> &x, double frequency, size_t from = 0) {
        const double w = 2.0 * std::numbers::pi * frequency / rate, coefficient = 2.0 * std::cos(w);
        double s1 = 0.0, s2 = 0.0;
        for (size_t i = from; i < x.size(); ++i) {
            const double s = x[i] + coefficient * s1 - s2;
            s2 = s1;
            s1 = s;
        }
        const double power = s1 * s1 + s2 * s2 - coefficient * s1 * s2;
        return 2.0 * std::sqrt(std::max(power, 0.0)) / static_cast<double>(x.size() - from);
    }

    /// The lag (in samples) of the strongest autocorrelation peak between `low` and `high`.
    size_t period_of(const std::vector<float> &x, size_t from, size_t low, size_t high) {
        size_t best = low;
        double best_value = -1e30;
        for (size_t lag = low; lag <= high; ++lag) {
            double sum = 0.0;
            for (size_t i = from; i + lag < x.size(); ++i) sum += static_cast<double>(x[i]) * x[i + lag];
            if (sum > best_value) {
                best_value = sum;
                best = lag;
            }
        }
        return best;
    }
} // namespace

int main() {
    // ---- noise: white is flat, pink falls 3 dB/octave, brown 6: measured as how much of the signal is fast wiggle ----------------------------------
    {
        const auto roughness = [](PatchBuilder::NoiseColor color) {
            PatchBuilder b;
            const auto def = b.build(b.noise(color, 7));
            const auto x = render(def, 48000);
            double diff = 0.0, level = 0.0;
            for (size_t i = 1; i < x.size(); ++i) {
                diff += static_cast<double>(x[i] - x[i - 1]) * (x[i] - x[i - 1]);
                level += static_cast<double>(x[i]) * x[i];
            }
            return std::sqrt(diff / level);
        };
        const double white = roughness(PatchBuilder::NoiseColor::White), pink = roughness(PatchBuilder::NoiseColor::Pink), brown = roughness(PatchBuilder::NoiseColor::Brown);
        check(white > 1.2 && pink < white * 0.8 && brown < pink * 0.7 && brown < 0.3, "white, pink and brown noise get progressively darker");
        PatchBuilder b;
        const auto brown_def = b.build(b.noise(PatchBuilder::NoiseColor::Brown, 3));
        const auto samples = render(brown_def, 48000);
        float peak = 0.0f;
        for (const float s : samples) peak = std::max(peak, std::fabs(s));
        check(peak <= 1.0f && rms(samples) > 0.05, "brown noise stays in range and is audible");
    }

    // ---- LFO and random modulators ---------------------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto def = b.build(b.lfo(Waveform::Sine, b.constant(5.0f), 0.5f, 2.0f));
        const auto x = render(def, 48000);
        float low = 10.0f, high = -10.0f;
        for (const float s : x) {
            low = std::min(low, s);
            high = std::max(high, s);
        }
        check(std::fabs(low - 1.5f) < 0.01f && std::fabs(high - 2.5f) < 0.01f, "an LFO swings offset +- depth");
        size_t crossings = 0;
        for (size_t i = 1; i < x.size(); ++i) crossings += (x[i - 1] < 2.0f) != (x[i] < 2.0f) ? 1 : 0;
        check(crossings >= 9 && crossings <= 11, "at its rate (5 Hz is ten crossings of the centre per second)");

        PatchBuilder r;
        const auto random_def = r.build(r.random(r.constant(10.0f), no_patch_node, 5));
        const auto y = render(random_def, 48000);
        std::set<float> distinct(y.begin(), y.end());
        bool bounded = true;
        for (const float s : y) bounded = bounded && s >= -1.0f && s <= 1.0f;
        check(bounded && distinct.size() >= 8 && distinct.size() <= 14, "a random modulator steps to about ten new values a second, in [-1, 1]");

        PatchBuilder g;
        const auto glide_def = g.build(g.random(g.constant(10.0f), g.constant(0.05f), 5));
        const auto z = render(glide_def, 48000);
        std::set<float> glided(z.begin(), z.end());
        check(glided.size() > 1000, "and glides between them when asked to");
    }

    // ---- envelopes -------------------------------------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto gate = b.param("gate", 0.0f, 0.0f, 1.0f);
        const auto def = b.build(b.envelope_ar(gate, 0.01f, 0.02f));
        PatchSource *source = nullptr;
        const auto idle = render(def, 480, &source);
        check(rms(idle) < 1e-6, "an AR envelope is silent until gated");
        source->set_param(usize{0}, 1.0f);
        AudioBuffer buffer(1, 2400);
        // The gate parameter is smoothed over a few milliseconds, then the 10 ms attack: after 50 ms it is at the top.
        (void)source->read(buffer, 2400);
        check(buffer.data(0)[2399] > 0.9f, "gate on: it rises to the top");
        source->set_param(usize{0}, 0.0f);
        (void)source->read(buffer, 2400);
        check(buffer.data(0)[2399] < 0.05f, "gate off: it falls away");
    }
    {
        // 0.5 s to a peak, then a sustain at 0.4, then (after the gate) a tail of two more points ending at zero.
        PatchBuilder b;
        const auto gate = b.param("gate", 0.0f, 0.0f, 1.0f);
        const PatchBuilder::EnvelopePoint points[] = {{0.005f, 1.0f, 0.0f}, {0.005f, 0.4f, 0.0f}, {0.01f, 0.1f, 0.0f}, {0.01f, 0.0f, 0.0f}};
        const auto def = b.build(b.envelope_segments(gate, points, 1));
        PatchSource *source = nullptr;
        (void)render(def, 512, &source);
        source->set_param(usize{0}, 1.0f);
        AudioBuffer buffer(1, 4800);
        (void)source->read(buffer, 4800);
        check(std::fabs(buffer.data(0)[4799] - 0.4f) < 0.01f, "a segmented envelope waits at its sustain point while the gate is high");
        float peak = 0.0f;
        for (u32 i = 0; i < 4800; ++i) peak = std::max(peak, buffer.data(0)[i]);
        check(peak > 0.97f, "after reaching the first point");
        source->set_param(usize{0}, 0.0f);
        (void)source->read(buffer, 4800);
        check(std::fabs(buffer.data(0)[4799]) < 0.01f, "and carries on through the remaining points to the end when the gate falls");
    }

    // ---- waveshapers -----------------------------------------------------------------------------------------------------------------------------
    {
        const auto shaped = [](PatchBuilder::Shape shape, float drive, float amount) {
            PatchBuilder b;
            const auto sine = b.oscillator(Waveform::Sine, b.constant(100.0f));
            return render(b.build(b.waveshape(sine, shape, b.constant(drive), amount)), 4800);
        };
        const auto clipped = shaped(PatchBuilder::Shape::Clip, 5.0f, 0.0f);
        size_t flat = 0;
        for (const float s : clipped) flat += std::fabs(std::fabs(s) - 1.0f) < 1e-6f ? 1 : 0;
        check(flat > clipped.size() / 2, "a hard clip flattens a driven sine");
        const auto folded = shaped(PatchBuilder::Shape::Fold, 3.0f, 0.0f);
        float fold_peak = 0.0f;
        for (const float s : folded) fold_peak = std::max(fold_peak, std::fabs(s));
        check(fold_peak <= 1.0001f && fold_peak > 0.9f && amplitude_at(folded, 300.0) > 0.05, "a fold stays in range and adds harmonics");
        const auto rectified = shaped(PatchBuilder::Shape::Rectify, 1.0f, 0.0f);
        bool positive = true;
        for (const float s : rectified) positive = positive && s >= 0.0f;
        check(positive, "rectification is one-sided");
        const auto crushed = shaped(PatchBuilder::Shape::Crush, 1.0f, 3.0f);
        std::set<float> levels(crushed.begin(), crushed.end());
        check(levels.size() <= 9, "a 3-bit crush has at most nine levels");
        const auto cubic = shaped(PatchBuilder::Shape::Chebyshev3, 1.0f, 0.0f);
        check(amplitude_at(cubic, 300.0) > 0.8 && amplitude_at(cubic, 100.0) < 0.05, "the third Chebyshev term turns a sine into its third harmonic");
    }

    // ---- a resonator bank rings at its frequencies ---------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const PatchBuilder::Resonance modes[] = {{1000.0f, 60.0f, 1.0f}};
        const auto def = b.build(b.resonator_bank(b.noise(false, 9), modes));
        const auto x = render(def, 48000);
        const double at = amplitude_at(x, 1000.0, 2000), away = amplitude_at(x, 4000.0, 2000);
        check(at > away * 5.0, "noise through a 1 kHz resonator comes out at 1 kHz");
    }

    // ---- waveguides: the delay loop sets the pitch ----------------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto trigger = b.param("pluck", 0.0f, 0.0f, 1.0f);
        const auto burst = b.multiply(b.noise(false, 3), b.math(PatchBuilder::MathOp::Greater, trigger, b.constant(0.5f)));
        const auto def = b.build(b.waveguide(burst, b.constant(220.0f), PatchBuilder::Waveguide::String, 0.999f, 0.9f));
        PatchSource *source = nullptr;
        (void)render(def, 128, &source);
        source->set_param(usize{0}, 1.0f);
        AudioBuffer burst_block(1, 480);
        (void)source->read(burst_block, 480); // a ten-millisecond noise burst (the gate parameter is smoothed over ~5 ms, so it needs a moment to open)
        source->set_param(usize{0}, 0.0f);
        std::vector<float> ring;
        AudioBuffer block(1, 4800);
        (void)source->read(block, 4800);
        (void)source->read(block, 4800);
        ring.assign(block.data(0), block.data(0) + 4800);
        const size_t lag = period_of(ring, 0, 100, 400);
        check(std::abs(static_cast<int>(lag) - 218) <= 3, "a string waveguide at 220 Hz repeats every ~218 samples");
        check(rms(ring) > 0.001, "and keeps ringing");

        PatchBuilder t;
        const auto t_trigger = t.param("blow", 0.0f, 0.0f, 1.0f);
        const auto t_burst = t.multiply(t.noise(false, 4), t.math(PatchBuilder::MathOp::Greater, t_trigger, t.constant(0.5f)));
        const auto tube = t.build(t.waveguide(t_burst, t.constant(220.0f), PatchBuilder::Waveguide::Tube, 0.999f, 0.9f));
        PatchSource *pipe = nullptr;
        (void)render(tube, 128, &pipe);
        pipe->set_param(usize{0}, 1.0f);
        (void)pipe->read(burst_block, 480);
        pipe->set_param(usize{0}, 0.0f);
        (void)pipe->read(block, 4800);
        (void)pipe->read(block, 4800);
        std::vector<float> tone(block.data(0), block.data(0) + 4800);
        check(amplitude_at(tone, 220.0) > amplitude_at(tone, 440.0) * 3.0, "a closed tube sounds the odd harmonics (220 Hz over 440 Hz)");
    }

    // ---- modal synthesis -----------------------------------------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto strike = b.param("strike", 0.0f, 0.0f, 1.0f);
        const Mode modes[] = {{800.0f, 0.4f, 1.0f}, {2000.0f, 0.2f, 0.5f}};
        const auto def = b.build(b.modal(strike, modes));
        PatchSource *source = nullptr;
        const auto silent = render(def, 2400, &source);
        check(rms(silent) < 1e-6, "a modal bank is silent until struck");
        source->set_param(usize{0}, 1.0f);
        AudioBuffer block(1, 9600);
        (void)source->read(block, 9600);
        std::vector<float> ring(block.data(0), block.data(0) + 9600);
        check(amplitude_at(ring, 800.0) > amplitude_at(ring, 1300.0) * 4.0 && amplitude_at(ring, 2000.0) > amplitude_at(ring, 1300.0) * 2.0, "a strike rings at its mode frequencies");
        check(rms(ring, 0, 1200) > rms(ring, 8000, 9600) * 3.0, "and decays");
    }

    // ---- granular: the grains carry the source's pitch, scaled by the pitch control -------------------------------------------------------------------------
    {
        auto sound = std::make_shared<SampleBuffer>();
        sound->channels = 1;
        sound->sample_rate = rate;
        auto samples = std::make_shared<std::vector<float>>(48000);
        for (size_t i = 0; i < samples->size(); ++i) (*samples)[i] = 0.8f * std::sin(2.0f * 3.14159265f * 500.0f * static_cast<float>(i) / rate);
        sound->samples = samples;
        const auto grains = [&](float pitch) {
            PatchBuilder b;
            const auto def = b.build(b.granular(sound, b.constant(0.4f), b.constant(80.0f), 0.05f, b.constant(pitch), 0.02f, 0.0f, 11));
            return render(def, 24000);
        };
        const auto plain = grains(1.0f), octave = grains(2.0f);
        check(rms(plain, 4000) > 0.05, "grains of a recorded sound make sound");
        check(amplitude_at(plain, 500.0, 4000) > amplitude_at(plain, 1000.0, 4000) * 2.0, "at the recording's pitch");
        check(amplitude_at(octave, 1000.0, 4000) > amplitude_at(octave, 500.0, 4000) * 2.0, "and an octave up when the pitch ratio is 2");
    }

    // ---- arithmetic, slew, sample and hold ---------------------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto three = b.constant(3.0f), two = b.constant(2.0f);
        const auto first = render(b.build(b.math(PatchBuilder::MathOp::Max, three, two)), 4);
        check(first[3] == 3.0f, "max");
        PatchBuilder c;
        check(render(c.build(c.math(PatchBuilder::MathOp::Greater, c.constant(3.0f), c.constant(2.0f))), 2)[1] == 1.0f, "greater is 1 or 0 (a gate from a comparison)");
        PatchBuilder m;
        check(std::fabs(render(m.build(m.math(PatchBuilder::MathOp::Modulo, m.constant(7.5f), m.constant(2.0f))), 2)[1] - 1.5f) < 1e-6f, "modulo");
        PatchBuilder k;
        check(render(k.build(k.clamp(k.constant(9.0f), -1.0f, 1.0f)), 2)[1] == 1.0f, "clamp");

        PatchBuilder s;
        const auto step = s.param("target", 0.0f, -10.0f, 10.0f);
        const auto def = s.build(s.slew(step, 0.1f, 0.1f));
        PatchSource *source = nullptr;
        (void)render(def, 64, &source);
        source->set_param(usize{0}, 1.0f);
        AudioBuffer block(1, 4800);
        (void)source->read(block, 4800);
        check(block.data(0)[100] < 0.2f && block.data(0)[4799] > 0.5f && block.data(0)[4799] < 1.0f, "a slew follows a jump over its time constant instead of stepping");

        PatchBuilder h;
        const auto source_value = h.param("input", 1.0f, -10.0f, 10.0f);
        const auto trigger = h.param("trigger", 0.0f, 0.0f, 1.0f);
        const auto hold_def = h.build(h.sample_hold(source_value, trigger));
        PatchSource *hold = nullptr;
        (void)render(hold_def, 256, &hold);
        hold->set_param(usize{1}, 1.0f); // rising edge: takes the current value
        AudioBuffer small(1, 4800);
        (void)hold->read(small, 4800);
        hold->set_param(usize{0}, 5.0f); // the input moves on, but the held value stays
        (void)hold->read(small, 4800);
        check(std::fabs(small.data(0)[4799] - 1.0f) < 0.05f, "sample and hold keeps the value from the trigger");
    }

    // ---- multichannel patches: one output node per channel ----------------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto left = b.oscillator(Waveform::Sine, b.constant(300.0f));
        const auto right = b.oscillator(Waveform::Sine, b.constant(700.0f));
        const PatchNode channels[2] = {left, right};
        PatchSource stereo(b.build(channels), rate);
        check(stereo.channel_count() == 2 && stereo.inspect().channels == 2, "a patch with two outputs is a stereo source");
        AudioBuffer out(2, 9600);
        check(stereo.read(out, 9600) == 9600, "and reads every channel");
        const std::vector<float> l(out.data(0), out.data(0) + 9600), r(out.data(1), out.data(1) + 9600);
        check(amplitude_at(l, 300.0) > 0.9 && amplitude_at(l, 700.0) < 0.05 && amplitude_at(r, 700.0) > 0.9 && amplitude_at(r, 300.0) < 0.05,
              "each channel carries its own node (300 Hz left, 700 Hz right)");

        const auto json = load_patch_json(R"({"nodes":[
            {"id":"l","type":"oscillator","waveform":"sine","frequency":200},
            {"id":"r","type":"oscillator","waveform":"saw","frequency":200},
            {"id":"c","type":"constant","value":0.5} ],
            "outputs":["l","r","c"]})"_ustr);
        check(json.has_value() && PatchSource(*json, rate).channel_count() == 3, "JSON names one node per channel with \"outputs\"");
        check(!load_patch_json(R"({"nodes":[{"id":"l","type":"constant"}],"outputs":["l","nope"]})"_ustr).has_value(), "and an unknown output node is an error");
    }

    // ---- a patch's controls: ranges, listing and use from a graph -------------------------------------------------------------------------------------------
    {
        PatchBuilder b;
        const auto frequency = b.param("frequency", 220.0f, 50.0f, 2000.0f);
        const auto def = b.build(b.oscillator(Waveform::Sine, frequency));
        auto source = std::make_shared<PatchSource>(def, rate);
        check(source->param_infos().size() == 1 && source->param_infos()[0].minimum == 50.0f && source->param_infos()[0].maximum == 2000.0f, "a patch lists its controls with ranges");
        source->set_param(usize{0}, 99999.0f);
        check(source->param_value(0) == 2000.0f, "values are clamped to the range");
        check(source->inspect().kind.cpp_string_view() == "patch", "and it describes itself");

        DspGraph graph;
        const NodeId synth = graph.add_source(source, "synth");
        const NodeId out = graph.add_output(1);
        (void)graph.connect(synth, out);
        check(graph.compile() && graph.find_parameter("synth.frequency") < graph.parameter_count(), "a graph lists a patch source's controls as node.parameter");
    }

    if (failures == 0) {
        std::cout << "AudioProceduralTest: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
