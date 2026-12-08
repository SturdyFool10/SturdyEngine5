#pragma once

#include <Audio/Dsp.hpp>
#include <Audio/Effects.hpp>
#include <Audio/Source.hpp>

#include <Foundation/Foundation.hpp>

#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace SFT::Audio {

    using PatchNode = u32;
    inline constexpr PatchNode no_patch_node = 0xFFFFFFFFu;

    struct PatchDef; // immutable, shared between instances

    /// Describes a synthesis patch as a graph of nodes evaluated per sample: oscillators, noise, ADSR envelopes, filters,
    /// delays, LFOs and arithmetic, plus named parameters a game drives live (engine RPM, wind speed, a trigger gate).
    /// Every node input is another node, so modulation of anything by anything (FM, ring mod, filter sweeps) falls out of
    /// wiring. Nodes only reference earlier nodes, so patches are acyclic by construction and evaluate in order.
    class PatchBuilder {
      public:
        PatchBuilder();
        ~PatchBuilder();
        PatchBuilder(PatchBuilder &&) noexcept;
        PatchBuilder &operator=(PatchBuilder &&) noexcept;

        PatchNode constant(f32 value);
        /// A named control input, smoothed over ~5 ms; set it with `PatchSource::set_param`.
        PatchNode param(const UString &name, f32 default_value = 0.0f);
        /// Oscillator at `frequency` Hz (a node: constant, parameter, envelope-driven...). `pulse_width` only affects Square.
        PatchNode oscillator(Waveform waveform, PatchNode frequency, PatchNode pulse_width = no_patch_node);
        PatchNode noise(bool pink = false, u32 seed = 1);
        /// ADSR envelope gated by `gate` (on above 0.5). Times in seconds.
        PatchNode envelope(PatchNode gate, f32 attack, f32 decay, f32 sustain, f32 release);
        /// State-variable filter; `cutoff` is a node in Hz (modulate it for sweeps and wah). Output is the chosen band.
        enum class Band : u8 { Low, Band, High };
        PatchNode filter(Band band, PatchNode input, PatchNode cutoff, f32 q = 0.7071f);
        PatchNode add(PatchNode a, PatchNode b);
        PatchNode multiply(PatchNode a, PatchNode b);
        /// `a + (b - a) * t`.
        PatchNode mix(PatchNode a, PatchNode b, PatchNode t);
        /// `input * scale + offset`.
        PatchNode scale(PatchNode input, f32 scale, f32 offset = 0.0f);
        /// Soft clipping (`tanh`) after `drive` gain: warm saturation.
        PatchNode saturate(PatchNode input, f32 drive = 1.0f);
        /// Feedback delay of up to `max_seconds`; `time` is a node in seconds.
        PatchNode delay(PatchNode input, f32 max_seconds, PatchNode time, f32 feedback = 0.0f);
        /// MIDI note number to Hz: `440 * 2^((note - 69) / 12)`.
        PatchNode midi_to_hz(PatchNode note);

        // ---- more generators and modulators -----------------------------------------------------------------------------------------
        enum class NoiseColor : u8 { White, Pink, Brown };
        /// White (flat), pink (-3 dB/octave) or brown (-6 dB/octave: rumble, wind, distant surf).
        PatchNode noise(NoiseColor color, u32 seed = 1);
        /// A low-frequency oscillator: `offset + depth * wave(rate)`, with `rate` in Hz as a node (wire a parameter to sweep it).
        PatchNode lfo(Waveform waveform, PatchNode rate, f32 depth = 1.0f, f32 offset = 0.0f, PatchNode pulse_width = no_patch_node);
        /// A new random value in [-1, 1] at `rate` Hz, gliding to each over `glide` seconds (a node; 0 or absent steps).
        PatchNode random(PatchNode rate, PatchNode glide = no_patch_node, u32 seed = 1);
        /// Holds `input` at each rising edge of `trigger` (above 0.5).
        PatchNode sample_hold(PatchNode input, PatchNode trigger);
        /// Follows `input` rising over `rise_seconds` and falling over `fall_seconds`: a lag for smoothing a jumpy game value.
        PatchNode slew(PatchNode input, f32 rise_seconds, f32 fall_seconds);

        /// Attack-release envelope gated by `gate`.
        PatchNode envelope_ar(PatchNode gate, f32 attack, f32 release);
        /// One stage of a multi-segment envelope: move to `level` over `seconds`; `curve` in (-1, 1) bends it (0 straight, positive slow
        /// start, negative fast start).
        struct EnvelopePoint {
            f32 seconds = 0.1f;
            f32 level = 1.0f;
            f32 curve = 0.0f;
        };
        /// A breakpoint envelope: from 0 it moves through `points` when `gate` goes high. With `sustain_index` >= 0 it waits at that point
        /// while the gate is high and carries on with the points after it when the gate falls; otherwise it falls to 0 over `release` on
        /// gate-off. With `loop` it starts over at the end for as long as the gate is high.
        PatchNode envelope_segments(PatchNode gate, std::span<const EnvelopePoint> points, i32 sustain_index = -1, bool loop = false, f32 release = 0.1f);

        enum class Shape : u8 {
            Clip,       ///< hard clip at +-1
            Fold,       ///< wavefold: folds back above +-1 (bright, metallic)
            Tanh,       ///< soft saturation
            Sine,       ///< sine fold: a different, smoother fold
            Chebyshev3, ///< adds a third harmonic
            Asymmetric, ///< tube-like: different curves above and below zero (even harmonics)
            Crush,      ///< bit reduction; `amount` is the bit depth
            Rectify,    ///< full-wave rectification (octave up)
        };
        /// A waveshaper after `drive` gain (a node; absent is 1). `amount` is the shape's own control (the bit depth for Crush, the bias
        /// for Asymmetric).
        PatchNode waveshape(PatchNode input, Shape shape, PatchNode drive = no_patch_node, f32 amount = 0.0f);

        /// One resonator of a bank: a band-pass at `frequency` with the given `q`, summed at `gain`.
        struct Resonance {
            f32 frequency = 440.0f;
            f32 q = 20.0f;
            f32 gain = 1.0f;
        };
        /// `input` through a bank of parallel resonators (formants, a struck body's colour, a tuned drone); `frequency_scale` (a node,
        /// absent is 1) moves every resonance at once.
        PatchNode resonator_bank(PatchNode input, std::span<const Resonance> resonances, PatchNode frequency_scale = no_patch_node);

        enum class Waveguide : u8 {
            String, ///< a plucked or bowed string: the loop's delay is one period
            Tube,   ///< a pipe closed at one end: odd harmonics only (clarinet-like)
        };
        /// A digital waveguide: `excitation` (a burst, noise, a breath) in a delay loop tuned to `frequency` Hz (a node). `decay` in (0, 1)
        /// is how much returns per trip around the loop (closer to 1 rings longer); `brightness` in [0, 1] is how much treble survives it.
        PatchNode waveguide(PatchNode excitation, PatchNode frequency, Waveguide kind = Waveguide::String, f32 decay = 0.995f, f32 brightness = 0.5f);

        /// A modal synth: a bank of damped resonators struck at each rising edge of `strike` (above 0.5), with strength `strike`'s value
        /// at that moment capped at 1. `frequency_scale` (a node, absent 1) retunes them. Use for bells, glass, wood, metal.
        PatchNode modal(PatchNode strike, std::span<const Mode> modes, PatchNode frequency_scale = no_patch_node);

        /// A granular synth over a recorded sound: small windowed grains read from `source` (mixed to mono) at `position` (0..1 through it,
        /// a node), `density` grains per second (a node), `pitch` as a playback ratio (a node, absent 1). `position_jitter` (a fraction of
        /// the sound) and `pitch_jitter` (a ratio spread) vary each grain; up to 32 overlap.
        PatchNode granular(std::shared_ptr<const SampleBuffer> source, PatchNode position, PatchNode density, f32 grain_seconds = 0.06f,
                           PatchNode pitch = no_patch_node, f32 position_jitter = 0.01f, f32 pitch_jitter = 0.0f, u32 seed = 1);

        enum class MathOp : u8 { Subtract, Divide, Min, Max, Abs, Power, Greater, Less, Sign, Floor, Modulo };
        /// Arithmetic beyond add and multiply (`Greater` and `Less` give 1 or 0, which gates and triggers can use).
        PatchNode math(MathOp op, PatchNode a, PatchNode b = no_patch_node);
        PatchNode clamp(PatchNode input, f32 minimum, f32 maximum);

        /// `param` with a range (shown to automation and UIs, and applied when a value is set).
        PatchNode param(const UString &name, f32 default_value, f32 minimum, f32 maximum);

        /// Marks the node that is the patch's output and builds the immutable definition.
        [[nodiscard]] std::shared_ptr<const PatchDef> build(PatchNode output);
        /// A multichannel patch: output node `i` is channel `i` (stereo is two nodes, 5.1 six; the usual layout for the count). Everything is
        /// still evaluated once per sample, so a shared LFO or noise source feeds all channels coherently, and independent ones decorrelate them.
        [[nodiscard]] std::shared_ptr<const PatchDef> build(std::span<const PatchNode> outputs);

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

    /// One playing instance of a patch (a `DataSource` with a channel per output node: mono unless built with several outputs). Parameters may be
    /// changed from any thread.
    class PatchSource final : public DataSource {
      public:
        PatchSource(std::shared_ptr<const PatchDef> def, u32 sample_rate);
        ~PatchSource() override;

        /// Sets a named parameter; returns false for an unknown name. Thread-safe and real-time safe.
        bool set_param(const ustr &name, f32 value) noexcept;
        [[nodiscard]] usize param_count() const noexcept;
        /// Every parameter with its range and default, in index order.
        [[nodiscard]] std::span<const ParameterInfo> param_infos() const noexcept;
        /// By index (the order of `param_infos`); clamped to the range. Safe from any thread.
        void set_param(usize index, f32 value) noexcept;
        [[nodiscard]] f32 param_value(usize index) const noexcept;

        /// Ends the source after `seconds` of audio (0 = play forever until the owner stops the voice).
        void set_duration(f32 seconds) noexcept { duration_frames_ = seconds > 0.0f ? static_cast<u64>(seconds * static_cast<f32>(sample_rate_)) : 0; }

        u32 channel_count() const override;
        u32 sample_rate() const override { return sample_rate_; }
        u32 read(AudioBuffer &out, u32 frames) override;
        bool finished() const override { return finished_; }
        UString kind() const override { return "patch"; }
        void describe(SourceInfo &out) const override;

      private:
        struct Runtime;
        std::shared_ptr<const PatchDef> def_;
        std::unique_ptr<Runtime> runtime_;
        u32 sample_rate_;
        u64 duration_frames_ = 0;
        u64 produced_ = 0;
        bool finished_ = false;
    };

} // namespace SFT::Audio
