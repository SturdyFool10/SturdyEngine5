#include <Audio/Media.hpp>

#include <Audio/Decoder.hpp>
#include <Audio/Encode.hpp>
#include <Audio/Introspect.hpp>

#include <algorithm>
#include <cmath>

namespace SFT::Audio {

    std::expected<std::string, UString> probe_file_json(const std::filesystem::path &path) {
        auto decoder = DecoderRegistry::global().open_file(path);
        if (!decoder) {
            return std::unexpected(decoder.error());
        }
        const AudioStreamInfo &info = (*decoder)->info();
        std::string json = "{\"codec\":" + json_quote(info.codec.cpp_string_view());
        json += ",\"channels\":" + std::to_string(info.channels) + ",\"sample_rate\":" + std::to_string(info.sample_rate);
        json += ",\"frames\":" + std::to_string(info.total_frames);
        json += ",\"duration_seconds\":" + std::to_string(info.sample_rate != 0 ? static_cast<f64>(info.total_frames) / info.sample_rate : 0.0);
        json += ",\"layout\":" + to_json(describe_layout(info.layout));
        json += ",\"tags\":{";
        for (usize i = 0; i < info.tags.size(); ++i) {
            if (i > 0) json += ',';
            json += json_quote(info.tags[i].first.cpp_string_view()) + ":" + json_quote(info.tags[i].second.cpp_string_view());
        }
        json += "},\"markers\":[";
        for (usize i = 0; i < info.markers.size(); ++i) {
            if (i > 0) json += ',';
            json += "{\"name\":" + json_quote(info.markers[i].name.cpp_string_view()) + ",\"frame\":" + std::to_string(info.markers[i].frame) + "}";
        }
        json += "]";
        if (info.loop) json += ",\"loop\":{\"start\":" + std::to_string(info.loop->start) + ",\"end\":" + std::to_string(info.loop->end) + "}";
        json += "}";
        return json;
    }

    std::string formats_json() {
        std::string json = "{\"encoders\":[";
        bool first = true;
        for (const AudioFormat format : EncoderRegistry::global().available()) {
            if (!first) json += ',';
            first = false;
            json += "{\"format\":" + std::to_string(static_cast<int>(format)) + ",\"name\":" + json_quote(format_name(format).cpp_string_view()) +
                    ",\"extension\":" + json_quote(format_extension(format).cpp_string_view()) + "}";
        }
        json += "],\"decoder_extensions\":[";
        first = true;
        for (const UString &extension : DecoderRegistry::global().supported_extensions()) {
            if (!first) json += ',';
            first = false;
            json += json_quote(extension.cpp_string_view());
        }
        json += "]}";
        return json;
    }

    std::expected<std::shared_ptr<SampleBuffer>, UString> apply_edit(const SampleBuffer &in, u32 operation, f64 a, f64 b) {
        namespace E = edit;
        const auto refuse = [](const char *message) { return std::unexpected(UString{message}); };
        std::shared_ptr<SampleBuffer> out;
        switch (operation) {
            case 0: out = E::slice(in, E::frames_at(in, a), E::frames_at(in, b)); break;
            case 1: out = E::remove(in, E::frames_at(in, a), E::frames_at(in, b)); break;
            case 2: out = E::reverse(in); break;
            case 3: out = E::gain(in, static_cast<f32>(a)); break;
            case 4: out = E::fade_in(in, E::frames_at(in, a)); break;
            case 5: out = E::fade_out(in, E::frames_at(in, a)); break;
            case 6:
            case 7: {
                E::NormalizeOptions options;
                if (operation == 6) {
                    options.target_peak_db = static_cast<f32>(a);
                } else {
                    options.target_lufs = static_cast<f32>(a);
                    if (b != 0.0) options.ceiling_db = static_cast<f32>(b);
                }
                auto normalized = E::normalize(in, options);
                if (!normalized) return std::unexpected(normalized.error());
                out = std::move(*normalized);
                break;
            }
            case 8: out = E::remove_dc(in); break;
            case 9: out = E::trim_silence(in, a != 0.0 ? static_cast<f32>(a) : -60.0f, b != 0.0 ? static_cast<f32>(b) : 10.0f); break;
            case 10:
                if (a < 1.0 || a > 255.0) return refuse("a channel count of 1..255 is needed");
                out = E::convert_channels(in, static_cast<u32>(a));
                break;
            case 11:
                if (a < 1000.0 || a > 768000.0) return refuse("a sample rate of 1000..768000 is needed");
                out = E::convert_rate(in, static_cast<u32>(a));
                break;
            case 12:
                if (!(a > 0.01) || a > 100.0) return refuse("a speed factor of 0.01..100 is needed");
                out = E::change_speed(in, a);
                break;
            case 13:
                if (!(a > 0.05) || a > 20.0) return refuse("a stretch ratio of 0.05..20 is needed");
                out = E::time_stretch(in, a);
                break;
            case 14:
                if (std::fabs(a) > 48.0) return refuse("a shift of at most 48 semitones is allowed");
                out = E::pitch_shift(in, a);
                break;
            case 15: out = E::pan(in, static_cast<f32>(std::clamp(a, -1.0, 1.0))); break;
            case 16:
                if (a < 1.0 || a > 10000.0) return refuse("a repeat count of 1..10000 is needed");
                out = E::repeat(in, static_cast<u32>(a));
                break;
            case 17: out = E::mid_side_encode(in); break;
            case 18: out = E::mid_side_decode(in); break;
            case 19:
                if (a < 1.0 || a > 24.0) return refuse("a bit depth of 1..24 is needed");
                out = E::quantize(in, static_cast<u32>(a), b != 0.0);
                break;
            default: return refuse("unknown edit operation");
        }
        if (!out || !out->samples) return refuse("the operation produced no audio");
        return out;
    }

} // namespace SFT::Audio
