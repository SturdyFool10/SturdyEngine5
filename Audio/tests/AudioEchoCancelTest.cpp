// The echo canceller learns a synthetic room (delay plus a few reflections) from a coloured far-end signal, removes the echo from
// the microphone, leaves a near-end talker intact while both talk, and passes the microphone through with no reference.

#include <Audio/EchoCancel.hpp>
#include <Audio/Effects.hpp>

#include <cmath>
#include <iostream>
#include <numbers>
#include <random>

using namespace SFT::Audio;
using SFT::f32;
using SFT::u32;
using SFT::usize;

namespace {
    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    constexpr u32 kRate = 48000;

    // Speech-like far end: noise through a one-pole low-pass, with slow level changes.
    std::vector<f32> far_end(usize frames, u32 seed) {
        std::mt19937 rng(seed);
        std::normal_distribution<f32> noise(0.0f, 1.0f);
        std::vector<f32> out(frames);
        f32 state = 0.0f;
        for (usize i = 0; i < frames; ++i) {
            state = 0.85f * state + 0.15f * noise(rng);
            const f32 level = 0.35f * (0.6f + 0.4f * std::sin(2.0f * std::numbers::pi_v<f32> * 3.0f * static_cast<f32>(i) / kRate));
            out[i] = state * level * 3.0f;
        }
        return out;
    }

    // The room: 12.5 ms direct path plus two reflections.
    std::vector<f32> through_room(const std::vector<f32> &x) {
        std::vector<f32> y(x.size(), 0.0f);
        const struct { usize delay; f32 gain; } taps[] = {{600, 0.55f}, {650, -0.2f}, {900, 0.15f}, {1700, 0.08f}};
        for (usize i = 0; i < x.size(); ++i) {
            for (const auto &t : taps) {
                if (i >= t.delay) y[i] += t.gain * x[i - t.delay];
            }
        }
        return y;
    }

    struct Run {
        std::vector<f32> out;
    };

    // Runs `mic` through a canceller keyed by `reference` in blocks of an awkward size.
    Run run(const std::vector<f32> &mic, const std::vector<f32> *reference, u32 block, f32 tail_ms = 128.0f, f32 double_talk = 0.8f) {
        auto effect = make_echo_canceller();
        effect->set_parameter("tail"_ustr, tail_ms);
        effect->set_parameter("double_talk"_ustr, double_talk);
        effect->prepare(static_cast<f32>(kRate), 1, block);
        Run result;
        result.out.reserve(mic.size());
        AudioBuffer buffer(1, block), key(1, block);
        for (usize at = 0; at < mic.size(); at += block) {
            const u32 n = static_cast<u32>(std::min<usize>(block, mic.size() - at));
            buffer.resize(1, n);
            key.resize(1, n);
            for (u32 i = 0; i < n; ++i) {
                buffer.data(0)[i] = mic[at + i];
                key.data(0)[i] = reference != nullptr ? (*reference)[at + i] : 0.0f;
            }
            effect->set_sidechain(reference != nullptr ? &key : nullptr);
            effect->process(buffer);
            for (u32 i = 0; i < n; ++i) result.out.push_back(buffer.data(0)[i]);
        }
        return result;
    }

    double energy(const std::vector<f32> &v, usize from, usize to) {
        double sum = 0.0;
        for (usize i = from; i < to && i < v.size(); ++i) sum += static_cast<double>(v[i]) * v[i];
        return sum;
    }
} // namespace

int main() {
    const usize seconds = 12;
    const usize frames = kRate * seconds;
    const auto reference = far_end(frames, 11);
    auto echo = through_room(reference);
    // A little sensor noise so the filter cannot be exact.
    {
        std::mt19937 rng(5);
        std::normal_distribution<f32> hiss(0.0f, 0.001f);
        for (f32 &s : echo) s += hiss(rng);
    }

    // Echo only: the output after training should be far quieter than the microphone.
    {
        const Run r = run(echo, &reference, 480);
        const usize from = kRate * 8, to = kRate * 12;
        const double erle = 10.0 * std::log10(energy(echo, from, to) / std::max(energy(r.out, from, to), 1e-12));
        std::cerr << "echo return loss enhancement: " << erle << " dB\n";
        check(erle > 25.0, "echo only: at least 25 dB of echo return loss enhancement after training");
        check(energy(r.out, 0, 128) < 1e-12, "the first block is silent (one block of latency)");
    }

    // Different callback sizes give the same result as one big block (the block accumulation is exact).
    {
        const usize shorter = kRate * 3;
        const std::vector<f32> mic(echo.begin(), echo.begin() + shorter), ref(reference.begin(), reference.begin() + shorter);
        const Run a = run(mic, &ref, 480), b = run(mic, &ref, 97);
        double worst = 0.0;
        for (usize i = 0; i < a.out.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(a.out[i] - b.out[i])));
        check(worst < 1e-4, "the result does not depend on the callback size");
    }

    // Double talk: a 440 Hz near-end talker from 8 s on must survive while the echo is still removed.
    {
        std::vector<f32> mic = echo;
        const f32 amplitude = 0.3f;
        for (usize i = kRate * 8; i < frames; ++i) mic[i] += amplitude * std::sin(2.0f * std::numbers::pi_v<f32> * 440.0f * static_cast<f32>(i) / kRate);
        const Run r = run(mic, &reference, 480);
        // Project the output onto the tone (the talker) over the double-talk stretch.
        double in_phase = 0.0, quadrature = 0.0;
        usize count = 0;
        for (usize i = kRate * 9; i < frames; ++i, ++count) {
            const f32 phase = 2.0f * std::numbers::pi_v<f32> * 440.0f * static_cast<f32>(i - 128) / kRate; // minus the latency
            in_phase += r.out[i] * std::sin(phase);
            quadrature += r.out[i] * std::cos(phase);
        }
        const double recovered = 2.0 * std::sqrt(in_phase * in_phase + quadrature * quadrature) / static_cast<double>(count);
        std::cerr << "near-end tone recovered at " << recovered << " (sent " << amplitude << ")\n";
        check(recovered > 0.8 * amplitude && recovered < 1.2 * amplitude, "double talk: the near-end talker comes through at about its own level");
        // What is left once the tone is taken out is residual echo.
        double residual = 0.0;
        for (usize i = kRate * 9; i < frames; ++i) {
            const f32 phase = 2.0f * std::numbers::pi_v<f32> * 440.0f * static_cast<f32>(i - 128) / kRate;
            const double tone = in_phase * 2.0 / static_cast<double>(count) * std::sin(phase) + quadrature * 2.0 / static_cast<double>(count) * std::cos(phase);
            residual += (r.out[i] - tone) * (r.out[i] - tone);
        }
        const double erle = 10.0 * std::log10(energy(echo, kRate * 9, frames) / std::max(residual, 1e-12));
        std::cerr << "echo left under double talk: " << erle << " dB down\n";
        check(erle > 15.0, "double talk: the echo stays suppressed while the near end talks");
    }

    // The room changes at 6 s (someone moves the laptop): the filter must find the new echo path, not mistake it for a talker.
    {
        std::vector<f32> mic = echo;
        std::vector<f32> moved(frames, 0.0f);
        const struct { usize delay; f32 gain; } taps[] = {{900, 0.5f}, {1200, 0.25f}, {2200, -0.1f}};
        for (usize i = 0; i < frames; ++i) {
            for (const auto &t : taps) {
                if (i >= t.delay) moved[i] += t.gain * reference[i - t.delay];
            }
        }
        for (usize i = kRate * 6; i < frames; ++i) mic[i] = moved[i];
        const Run r = run(mic, &reference, 480);
        const usize from = kRate * 11;
        const double erle = 10.0 * std::log10(energy(mic, from, frames) / std::max(energy(r.out, from, frames), 1e-12));
        std::cerr << "after the room changed: " << erle << " dB\n";
        check(erle > 20.0, "the filter re-learns after the echo path changes");
    }

    // No reference: untouched (delayed by the block).
    {
        const std::vector<f32> mic(echo.begin(), echo.begin() + kRate);
        const Run r = run(mic, nullptr, 480);
        double worst = 0.0;
        for (usize i = 200; i < mic.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(r.out[i] - mic[i - 128])));
        check(worst < 1e-6, "without a far-end signal the microphone passes through");
    }

    // A catalog effect with its parameters and meters.
    {
        auto made = make_effect(EffectSpec{EffectKind::EchoCanceller, {{"tail"_ustr, 64.0f}}}, static_cast<f32>(kRate), 2, 512);
        check(made.has_value() && (*made)->accepts_sidechain() && (*made)->latency_frames() == 128 && (*made)->parameter_count() == 3, "the echo canceller is a catalog effect that takes a sidechain");
        std::vector<Property> meters;
        if (made) (*made)->meters(meters);
        check(meters.size() == 2, "it reports its echo return loss and double-talk state");
    }

    return failures == 0 ? 0 : 1;
}
