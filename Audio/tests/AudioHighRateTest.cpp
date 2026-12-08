// Ultra-high-rate audio: the engine mixes and streams at up to 384 kHz in 32-bit float. A stream at the engine's rate must pass through
// with its ultrasonic content intact, and conversions between rates must keep what both rates can carry.

#include <Audio/Decoder.hpp>
#include <Audio/Effects.hpp>
#include <Audio/Encode.hpp>
#include <Audio/Mixer.hpp>
#include <Audio/Source.hpp>
#include <Audio/Spatial.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <numbers>
#include <random>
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

    AudioEngineConfig config_at(u32 rate, const SpeakerLayout &layout = SpeakerLayout::stereo()) {
        AudioEngineConfig c;
        c.sample_rate = rate;
        c.outputs = {OutputDesc{OutputDesc::Kind::Speakers, "main", layout}};
        c.mix_threads = 0;
        return c;
    }

    /// Amplitude of the component of `x` at `frequency` (Goertzel).
    double amplitude_at(const std::vector<float> &x, double frequency, double rate) {
        const double w = 2.0 * std::numbers::pi * frequency / rate;
        const double coefficient = 2.0 * std::cos(w);
        double s1 = 0.0, s2 = 0.0;
        for (const float v : x) {
            const double s = v + coefficient * s1 - s2;
            s2 = s1;
            s1 = s;
        }
        const double power = s1 * s1 + s2 * s2 - coefficient * s1 * s2;
        return 2.0 * std::sqrt(std::max(power, 0.0)) / static_cast<double>(x.size());
    }

    std::vector<float> tone(u32 rate, double frequency, double amplitude, double seconds, u32 channels = 2) {
        const auto frames = static_cast<size_t>(seconds * rate);
        std::vector<float> out(frames * channels);
        for (size_t i = 0; i < frames; ++i) {
            const auto v = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(i) / rate));
            for (u32 c = 0; c < channels; ++c) out[i * channels + c] = v;
        }
        return out;
    }

    /// Plays `stream_samples` (stereo, at `stream_rate`) on an engine at `engine_rate` and returns the left channel of the output once
    /// the stream is running (the settling at the start and the end are left out).
    std::vector<float> through_engine(u32 engine_rate, u32 stream_rate, const std::vector<float> &stream_samples) {
        AudioEngine engine(config_at(engine_rate));
        engine.set_listener({});
        auto feed = std::make_shared<LiveSource>(2, stream_rate, engine_rate, stream_samples.size() / 2 + 4096);
        feed->push(stream_samples.data(), stream_samples.size() / 2);
        PlayParams p;
        p.source = feed;
        p.spatial = false;
        engine.play(std::move(p));
        const u32 block = engine.config().block_frames;
        const auto blocks = static_cast<size_t>(static_cast<double>(stream_samples.size() / 2) / stream_rate * engine_rate / block);
        std::vector<float> out;
        for (size_t b = 0; b < blocks; ++b) {
            engine.render_block();
            if (b >= 2 && b + 2 < blocks) {
                for (u32 i = 0; i < block; ++i) out.push_back(engine.bed(0).data(0)[i]);
            }
        }
        return out;
    }
} // namespace

int main() {
    // ---- limits and the block size that follows the rate -------------------------------------------------------------------------
    {
        AudioEngine low(config_at(48000)), high(config_at(384000)), absurd(config_at(1000000)), tiny(config_at(100));
        check(low.config().block_frames == 256, "48 kHz keeps 256-frame blocks");
        check(high.config().block_frames == 2048, "384 kHz mixes 2048-frame blocks, the same few milliseconds");
        check(absurd.config().sample_rate == max_sample_rate && tiny.config().sample_rate == min_sample_rate, "rates outside 8-384 kHz are clamped");
    }

    // ---- 384 kHz in, 384 kHz out: the ultrasonic band survives untouched -----------------------------------------------------------
    {
        const std::vector<float> in = tone(384000, 100000.0, 0.3, 0.25);
        const std::vector<float> out = through_engine(384000, 384000, in);
        check(out.size() > 20000, "the 384 kHz engine produced audio");
        const double at_100k = amplitude_at(out, 100000.0, 384000.0);
        check(std::fabs(at_100k - 0.3) < 0.005, "a 100 kHz tone passes through a 384 kHz engine at full level");
        check(amplitude_at(out, 1000.0, 384000.0) < 0.002, "and nothing is added elsewhere");
        float peak = 0.0f;
        for (const float v : out) peak = std::max(peak, std::fabs(v));
        check(peak < 0.301f && peak > 0.295f, "sample for sample: no gain change, no clipping");
    }

    // ---- 192 kHz into a 384 kHz engine: upsampled with the band intact -------------------------------------------------------------
    {
        const std::vector<float> in = tone(192000, 60000.0, 0.3, 0.25);
        const std::vector<float> out = through_engine(384000, 192000, in);
        const double level = amplitude_at(out, 60000.0, 384000.0);
        check(std::fabs(level - 0.3) < 0.015, "a 60 kHz tone survives 192 -> 384 kHz conversion (flat, not drooped like a cubic)");
        // The spectral images of a 60 kHz tone sampled at 192 kHz sit at 192 - 60 = 132 kHz and 192 + 60 = 252 kHz. (324 kHz would be
        // the tone's own mirror: above 192 kHz a 384 kHz signal's frequencies fold back.)
        check(amplitude_at(out, 132000.0, 384000.0) < 0.001 && amplitude_at(out, 252000.0, 384000.0) < 0.001,
              "and the images above the source's Nyquist are suppressed by more than 50 dB");
    }

    // ---- 384 kHz into a 48 kHz engine: the audible band kept, the ultrasonic band filtered not aliased -------------------------------
    {
        const std::vector<float> audible = tone(384000, 10000.0, 0.3, 0.3);
        const std::vector<float> out = through_engine(48000, 384000, audible);
        check(std::fabs(amplitude_at(out, 10000.0, 48000.0) - 0.3) < 0.02, "a 10 kHz tone survives 384 -> 48 kHz conversion");

        const std::vector<float> ultrasonic = tone(384000, 100000.0, 0.3, 0.3);
        const std::vector<float> down = through_engine(48000, 384000, ultrasonic);
        float peak = 0.0f;
        for (const float v : down) peak = std::max(peak, std::fabs(v));
        check(peak < 0.01f, "a 100 kHz tone is removed rather than aliased into the audible band");
    }

    // ---- files: 384 kHz audio is written and read back as it is ---------------------------------------------------------------------
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("sturdy_audio_highrate_" + std::to_string(std::random_device{}()));
        std::filesystem::create_directories(dir);
        auto buffer = std::make_shared<SampleBuffer>();
        buffer->channels = 2;
        buffer->sample_rate = 384000;
        buffer->samples = std::make_shared<const std::vector<float>>(tone(384000, 100000.0, 0.3, 0.05));

        EncodeOptions wav;
        wav.format = AudioFormat::Wav;
        wav.sample_format = SampleFormat::Float32;
        check(encode_buffer(dir / "hifi.wav", *buffer, wav).has_value(), "a 384 kHz float WAV is written");
        auto wav_back = load_sound_file(dir / "hifi.wav");
        check(wav_back && (*wav_back)->sample_rate == 384000 && (*wav_back)->frames() == buffer->frames(), "and read back at 384 kHz with every frame");
        bool exact = wav_back.has_value();
        for (size_t i = 0; exact && i < buffer->samples->size(); ++i) exact = (*(*wav_back)->samples)[i] == (*buffer->samples)[i];
        check(exact, "bit for bit");
#if STURDY_AUDIO_ENCODE_FLAC
        EncodeOptions flac;
        flac.format = AudioFormat::Flac;
        flac.sample_format = SampleFormat::Int24;
        check(encode_buffer(dir / "hifi.flac", *buffer, flac).has_value(), "a 384 kHz FLAC is written");
        auto flac_back = load_sound_file(dir / "hifi.flac");
        check(flac_back && (*flac_back)->sample_rate == 384000 && (*flac_back)->frames() == buffer->frames(), "and read back at 384 kHz");
        if (flac_back) {
            std::vector<float> left;
            for (size_t i = 0; i < (*flac_back)->samples->size(); i += 2) left.push_back((*(*flac_back)->samples)[i]);
            check(std::fabs(amplitude_at(left, 100000.0, 384000.0) - 0.3) < 0.002, "with its ultrasonic tone intact");
        }
#endif
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // ---- the whole mixer at 384 kHz: a positioned voice, a reverb bus and effects ----------------------------------------------------
    {
        AudioEngine engine(config_at(384000));
        engine.set_listener({});
        const BusId reverb = engine.add_reverb_bus(primary_output, "room", 1.2f);
        const BusId voices = engine.add_bus(primary_output, "voices");
        EffectSpec compressor(EffectKind::Compressor);
        check(engine.add_effect(voices, compressor), "an effect goes on a bus at 384 kHz");
        auto phase = std::make_shared<double>(0.0);
        PlayParams p;
        p.source = std::make_shared<CallbackSource>(1, 384000, [phase](AudioBuffer &out, u32 frames) {
            for (u32 i = 0; i < frames; ++i) {
                out.data(0)[i] = 0.4f * static_cast<float>(std::sin(*phase));
                *phase += 2.0 * std::numbers::pi * 3000.0 / 384000.0;
            }
            return frames;
        });
        p.bus = voices;
        p.aux_bus = reverb;
        p.aux_send = 0.3f;
        p.position = {-3.0f, 0.0f, -2.0f};
        engine.play(std::move(p));
        float left = 0.0f, right = 0.0f;
        bool finite = true;
        for (int b = 0; b < 40; ++b) {
            engine.render_block();
            for (u32 i = 0; i < engine.config().block_frames; ++i) {
                const float l = engine.bed(0).data(0)[i], r = engine.bed(0).data(1)[i];
                finite = finite && std::isfinite(l) && std::isfinite(r);
                left = std::max(left, std::fabs(l));
                right = std::max(right, std::fabs(r));
            }
        }
        check(finite, "nothing in the 384 kHz mix is NaN or infinite");
        check(left > 0.05f && left > right * 1.5f, "a voice on the left is heard on the left at 384 kHz");
    }

    if (failures == 0) {
        std::cout << "AudioHighRateTest: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
