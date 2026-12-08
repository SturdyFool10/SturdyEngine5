// Every source, effect, bus, voice and output describes itself as plain data and as JSON.

#include <Audio/Effects.hpp>
#include <Audio/Introspect.hpp>
#include <Audio/Mixer.hpp>
#include <Audio/Patch.hpp>
#include <Audio/Source.hpp>

#include <cctype>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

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

    // `string == "literal"` is ambiguous between UString and ustr; an exact match settles it.
    bool operator==(const SFT::UString &a, const char *b) { return a.cpp_string_view() == std::string_view{b}; }

    const Property *find(const std::vector<Property> &list, std::string_view name) {
        for (const Property &p : list) {
            if (p.name.cpp_string_view() == name) return &p;
        }
        return nullptr;
    }

    // A strict little JSON reader: true only if the whole text is exactly one well-formed value.
    class JsonCheck {
      public:
        explicit JsonCheck(std::string_view text) : text_(text) {}
        bool valid() {
            skip();
            if (!value()) return false;
            skip();
            return pos_ == text_.size();
        }

      private:
        void skip() {
            while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\n' || text_[pos_] == '\t' || text_[pos_] == '\r')) ++pos_;
        }
        bool literal(std::string_view word) {
            if (text_.substr(pos_, word.size()) != word) return false;
            pos_ += word.size();
            return true;
        }
        bool string() {
            if (pos_ >= text_.size() || text_[pos_] != '"') return false;
            ++pos_;
            while (pos_ < text_.size() && text_[pos_] != '"') {
                if (static_cast<unsigned char>(text_[pos_]) < 0x20) return false;
                if (text_[pos_] == '\\') ++pos_;
                ++pos_;
            }
            if (pos_ >= text_.size()) return false;
            ++pos_;
            return true;
        }
        bool number() {
            const size_t start = pos_;
            if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
            bool digits = false;
            while (pos_ < text_.size() && (std::isdigit(static_cast<unsigned char>(text_[pos_])) || text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E' ||
                                           text_[pos_] == '+' || text_[pos_] == '-')) {
                digits = digits || std::isdigit(static_cast<unsigned char>(text_[pos_]));
                ++pos_;
            }
            return digits && pos_ > start;
        }
        bool value() {
            skip();
            if (pos_ >= text_.size()) return false;
            switch (text_[pos_]) {
                case '{': {
                    ++pos_;
                    skip();
                    if (pos_ < text_.size() && text_[pos_] == '}') return ++pos_, true;
                    for (;;) {
                        skip();
                        if (!string()) return false;
                        skip();
                        if (pos_ >= text_.size() || text_[pos_++] != ':') return false;
                        if (!value()) return false;
                        skip();
                        if (pos_ >= text_.size()) return false;
                        if (text_[pos_] == ',') { ++pos_; continue; }
                        return text_[pos_++] == '}';
                    }
                }
                case '[': {
                    ++pos_;
                    skip();
                    if (pos_ < text_.size() && text_[pos_] == ']') return ++pos_, true;
                    for (;;) {
                        if (!value()) return false;
                        skip();
                        if (pos_ >= text_.size()) return false;
                        if (text_[pos_] == ',') { ++pos_; continue; }
                        return text_[pos_++] == ']';
                    }
                }
                case '"': return string();
                case 't': return literal("true");
                case 'f': return literal("false");
                case 'n': return literal("null");
                default: return number();
            }
        }
        std::string_view text_;
        size_t pos_ = 0;
    };

    bool valid_json(const std::string &text) { return JsonCheck(text).valid(); }
    bool has(const std::string &text, std::string_view fragment) { return text.find(fragment) != std::string::npos; }

    AudioEngineConfig config() {
        AudioEngineConfig c;
        c.block_frames = 256;
        c.mix_threads = 0;
        c.outputs = {OutputDesc{OutputDesc::Kind::Speakers, "main", SpeakerLayout::surround_5_1()}};
        return c;
    }
} // namespace

int main() {
    // ---- sources ------------------------------------------------------------------------------------------------------------------
    {
        auto samples = std::make_shared<SampleBuffer>();
        samples->channels = 2;
        samples->sample_rate = 44100;
        samples->samples = std::make_shared<const std::vector<float>>(44100 * 2, 0.1f);
        samples->markers.push_back(AudioMarker{"cue", 100});
        BufferSource buffer(samples, 48000, true);
        const SourceInfo info = buffer.inspect();
        check(info.kind == "buffer" && info.channels == 2 && info.sample_rate == 48000 && info.native_rate == 44100, "a buffer says what it is and both its rates");
        check(info.seekable && info.supports_rate && !info.live && info.length_frames == 44100 && std::fabs(info.duration_seconds - 1.0) < 1e-9, "its capabilities and length");
        check(info.layout.kind == "speakers" && info.layout.channels == 2 && info.layout.speakers.size() == 2, "its channel layout, role by role");
        const Property *loop = find(info.details, "looping");
        check(loop != nullptr && std::get<bool>(loop->value), "kind-specific details: looping");
        const Property *markers = find(info.details, "markers");
        check(markers != nullptr && std::get<SFT::i64>(markers->value) == 1, "and its markers");

        LiveSource live(2, 96000, 48000, 1 << 16);
        std::vector<float> frames(9600 * 2, 0.2f);
        live.push(frames.data(), 9600);
        AudioBuffer out(2, 64);
        live.read(out, 64);
        const SourceInfo live_info = live.inspect();
        check(live_info.kind == "live" && live_info.live && live_info.native_rate == 96000 && live_info.sample_rate == 48000, "a live feed: kind, flag and both rates");
        const Property *buffered = find(live_info.details, "buffered_frames");
        check(buffered != nullptr && std::get<SFT::i64>(buffered->value) > 9000, "its backlog");
        check(find(live_info.details, "underruns") && find(live_info.details, "dropped_frames") && find(live_info.details, "overflowed_frames") &&
                  find(live_info.details, "rate_adjustment") && find(live_info.details, "anti_aliased"),
              "and its health counters");
        const Property *anti = find(live_info.details, "anti_aliased");
        check(anti != nullptr && std::get<bool>(anti->value), "it reports that it filters a faster feed");

        RateConverter converter(std::make_shared<CallbackSource>(1, 24000, [](AudioBuffer &, u32 frames) { return frames; }), 256, 48000);
        const SourceInfo wrapped = converter.inspect();
        check(wrapped.kind == "rate_converter" && wrapped.inputs.size() == 1 && wrapped.inputs[0].kind == "callback" && wrapped.inputs[0].sample_rate == 24000,
              "a wrapper reports what it wraps");

        struct Custom final : DataSource {
            u32 channel_count() const override { return 1; }
            u32 sample_rate() const override { return 48000; }
            u32 read(AudioBuffer &, u32) override { return 0; }
        } custom;
        check(custom.inspect().kind == "custom", "an application's own source describes itself too");
    }

    // ---- effects ------------------------------------------------------------------------------------------------------------------
    {
        auto compressor = make_effect(EffectSpec(EffectKind::Compressor, {{"threshold", -30.0f}, {"ratio", 8.0f}}), 48000.0f, 2, 256);
        check(compressor.has_value(), "a compressor is made");
        const EffectInfo before = describe_effect(**compressor);
        check(before.name == "Compressor" && before.kind == "compressor", "an effect names itself and its catalog kind");
        check(before.sample_rate == 48000 && before.channels == 2 && before.max_block_frames == 256, "what it was prepared for");
        bool found_threshold = false;
        for (const ParameterState &p : before.parameters) {
            if (p.name == "threshold") {
                found_threshold = p.unit == "dB" && std::fabs(p.value + 30.0f) < 1e-4f && p.minimum < p.maximum;
            }
        }
        check(found_threshold, "every parameter with unit, range and current value");
        AudioBuffer loud(2, 256);
        for (int block = 0; block < 20; ++block) {
            for (u32 c = 0; c < 2; ++c) {
                for (u32 i = 0; i < 256; ++i) loud.data(c)[i] = 0.9f * std::sin(0.1f * static_cast<float>(i + block * 256));
            }
            (*compressor)->process(loud);
        }
        const EffectInfo after = describe_effect(**compressor);
        const Property *reduction = find(after.meters, "gain_reduction");
        check(reduction != nullptr && std::get<SFT::f64>(reduction->value) < -3.0, "a compressor's meter shows how hard it is working");

        auto eq = make_effect(EffectSpec(EffectKind::Equalizer), 96000.0f, 2, 512);
        check(eq && describe_effect(**eq).kind == "equalizer" && describe_effect(**eq).sample_rate == 96000, "any catalog effect describes itself");
        auto limiter = make_effect(EffectSpec(EffectKind::Limiter), 48000.0f, 2, 256);
        check(limiter && describe_effect(**limiter).latency_frames > 0 && describe_effect(**limiter).latency_seconds > 0.0, "latency in frames and seconds");
    }

    // ---- the engine, outputs and buses ---------------------------------------------------------------------------------------------
    AudioEngine engine(config());
    engine.set_listener({});
    engine.set_output_device(0, "Test Speakers");
    const BusId voices_bus = engine.add_bus(primary_output, "voices", no_bus, 0.8f);
    EffectSpec comp(EffectKind::Compressor);
    comp.set("threshold", -20.0f);
    check(engine.add_effect(voices_bus, comp), "an effect goes on a bus");
    engine.set_effect_parameter(voices_bus, 0, "ratio", 100.0f); // beyond the range: clamped like the effect will
    engine.set_bus_volume(voices_bus, 0.5f);
    engine.set_bus_muted(voices_bus, true);

    const EngineInfo engine_info = engine.describe();
    check(engine_info.sample_rate == 48000 && engine_info.block_frames == 256 && engine_info.outputs.size() == 1 && engine_info.buses.size() == 2, "the engine: format, outputs and buses");
    check(engine_info.max_voices > 0 && engine_info.mix_threads >= 1 && !engine_info.simd.empty(), "limits and what the kernels run on");
    const OutputInfo &output = engine_info.outputs[0];
    check(output.kind == "speakers" && output.device == "Test Speakers" && output.layout.channels == 6 && output.layout.speakers.size() == 6, "an output: kind, device and its speakers");
    check(output.layout.speakers[3].role == "lfe" && output.layout.speakers[2].role == "center", "speakers by role");

    const auto bus = engine.describe_bus(voices_bus);
    check(bus && bus->name == "voices" && bus->parent == engine.master_bus() && !bus->master && std::fabs(bus->volume - 0.5f) < 1e-6f && bus->muted, "a bus: name, parent, volume and mute");
    check(bus && bus->effects.size() == 1 && bus->effects[0].kind == "compressor", "its effect chain");
    float ratio = 0.0f;
    if (bus) for (const ParameterState &p : bus->effects[0].parameters) if (p.name == "ratio") ratio = p.value;
    check(ratio > 1.0f && ratio <= 100.0f && ratio < 100.5f, "parameter changes show up, clamped to the range");
    const auto master = engine.describe_bus(engine.master_bus());
    check(master && master->master && master->effects.size() == 1 && master->effects[0].name == "Master limiter" && find(master->effects[0].meters, "gain_reduction"), "the master bus reports its limiter and its meter");
    check(master && master->children.size() == 1 && master->children[0] == voices_bus, "and its children");
    check(!engine.describe_bus(9999).has_value() && !engine.describe_output(7).has_value() && !engine.describe_voice(123456).has_value(), "unknown ids describe nothing");

    // ---- voices --------------------------------------------------------------------------------------------------------------------
    engine.set_bus_muted(voices_bus, false);
    engine.set_bus_volume(voices_bus, 1.0f);
    auto feed = std::make_shared<LiveSource>(2, 48000, 48000, 1 << 16);
    std::vector<float> chatter(48000 * 2, 0.3f);
    feed->push(chatter.data(), 48000);
    PlayParams params;
    params.source = feed;
    params.bus = voices_bus;
    params.spatial = true;
    params.position = {-4.0f, 0.0f, -3.0f};
    params.volume = 0.8f;
    const VoiceId id = engine.play(std::move(params));
    for (int i = 0; i < 20; ++i) engine.render_block();
    engine.set_position(id, {2.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f});
    for (int i = 0; i < 4; ++i) engine.render_block();
    const auto voice = engine.describe_voice(id);
    check(voice.has_value(), "a playing voice can be described");
    if (voice) {
        check(voice->state == "playing" && voice->spatial && voice->space == "world" && voice->panner == "vbap", "its state and how it is placed");
        check(voice->buses.size() == 1 && voice->buses[0] == voices_bus && std::fabs(voice->volume - 0.8f) < 1e-6f, "its bus and volume");
        check(voice->source.kind == "live" && voice->source.live, "the source it is playing");
        check(std::fabs(voice->position[0] - 2.0f) < 1e-6f && std::fabs(voice->velocity[2] - 1.0f) < 1e-6f, "where it is, as last moved");
        check(voice->effective_gain > 0.0f && voice->distance > 1.0f && voice->direction[0] > 0.5f, "what the mixer is doing with it: gain, distance, direction (to the right)");
        check(voice->position_seconds_now > 0.0, "how far into its sound it is");
        check(voice->rolloff == "inverse" && voice->max_distance > voice->min_distance && voice->use_acoustics, "its distance model");
    }
    const auto listed = engine.voice_ids();
    check(listed.size() == 1 && listed[0] == id, "voices can be listed");
    const EngineInfo busy = engine.describe();
    check(busy.voices == 1 && busy.physical_voices == 1 && busy.clock_seconds > 0.0 && busy.master_peak > 0.0f, "live counters");

    // ---- JSON ----------------------------------------------------------------------------------------------------------------------
    {
        const std::string text = to_json(busy);
        check(valid_json(text), "the whole engine description is valid JSON");
        check(has(text, "\"sample_rate\":48000") && has(text, "\"name\":\"Master limiter\"") && has(text, "\"device\":\"Test Speakers\"") && has(text, "\"role\":\"lfe\""), "with the same field names");
        check(valid_json(to_json(*voice)) && has(to_json(*voice), "\"state\":\"playing\"") && has(to_json(*voice), "\"kind\":\"live\""), "a voice as JSON");
        LiveSource sample_feed(1, 44100, 48000, 4096);
        check(valid_json(to_json(sample_feed.inspect())), "a source as JSON");
        auto compressor = make_effect(EffectSpec(EffectKind::Compressor), 48000.0f, 2, 256);
        check(valid_json(to_json(describe_effect(**compressor))) && has(to_json(describe_effect(**compressor)), "\"kind\":\"compressor\""), "an effect as JSON");
    }

    // ---- gone is gone --------------------------------------------------------------------------------------------------------------
    engine.stop(id);
    for (int i = 0; i < 4; ++i) engine.render_block();
    (void)engine.pump();
    check(!engine.describe_voice(id).has_value() && engine.voice_ids().empty(), "a finished voice is not described after pump");

    if (failures == 0) {
        std::cout << "AudioIntrospectTest: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
