// ALAC encoding with Apple's reference encoder and the in-house M4A writer: every file written here is decoded again (through the MP4 demuxer
// and the ALAC decoder) and must match what went in, sample for sample at the chosen depth, for packet boundaries, 1 to 8 channels, three bit
// depths and rates above 65.5 kHz.

#include <Audio/Decoder.hpp>
#include <Audio/Encode.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <random>
#include <string>

using namespace SFT::Audio;
using SFT::f32;
using SFT::u32;
using SFT::u64;
using SFT::usize;

namespace {
    int failures = 0;
    void check(bool ok, const std::string &what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    SampleBuffer make_buffer(u32 channels, u32 rate, usize frames, u32 seed) {
        SampleBuffer buffer;
        buffer.channels = channels;
        buffer.sample_rate = rate;
        auto samples = std::make_shared<std::vector<f32>>(frames * channels);
        std::mt19937 rng(seed);
        std::normal_distribution<f32> noise(0.0f, 0.02f);
        for (usize i = 0; i < frames; ++i) {
            for (u32 c = 0; c < channels; ++c) {
                const double tone = 0.5 * std::sin(2.0 * std::numbers::pi * (200.0 + 90.0 * c) * static_cast<double>(i) / rate);
                (*samples)[i * channels + c] = std::clamp(static_cast<f32>(tone) + noise(rng), -1.0f, 1.0f);
            }
        }
        buffer.samples = std::move(samples);
        return buffer;
    }

    struct Decoded {
        u32 channels = 0, rate = 0;
        u64 total_frames = 0;
        std::vector<f32> samples;
    };

    std::optional<Decoded> decode(const std::filesystem::path &path) {
        auto decoder = DecoderRegistry::global().open_file(path);
        if (!decoder) {
            std::cerr << "  decode error: " << decoder.error().cpp_string_view() << '\n';
            return std::nullopt;
        }
        Decoded out;
        out.channels = (*decoder)->info().channels;
        out.rate = (*decoder)->info().sample_rate;
        out.total_frames = (*decoder)->info().total_frames;
        std::vector<f32> block(4096 * out.channels);
        while (const u64 got = (*decoder)->read(block.data(), 4096)) out.samples.insert(out.samples.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(got * out.channels));
        return out;
    }

    /// Encodes, decodes and compares. `step` is the quantization the depth implies (what a sample may differ by).
    void round_trip(u32 channels, u32 rate, usize frames, SampleFormat format, double scale, const std::string &label) {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / ("alac_roundtrip_" + std::to_string(channels) + "_" + std::to_string(rate) + "_" + std::to_string(frames) + ".m4a");
        const SampleBuffer source = make_buffer(channels, rate, frames, 11 + channels);
        EncodeOptions options;
        options.format = AudioFormat::Alac;
        options.sample_format = format;
        options.dither = false;
        auto written = encode_buffer(path, source, options);
        check(written.has_value(), label + ": the file is written" + (written ? "" : " (" + std::string(written.error().cpp_string_view()) + ")"));
        if (!written) return;
        const auto decoded = decode(path);
        check(decoded.has_value(), label + ": the file decodes");
        if (!decoded) {
            std::filesystem::remove(path);
            return;
        }
        check(decoded->channels == channels && decoded->rate == rate, label + ": channels and rate survive");
        check(decoded->total_frames == frames && decoded->samples.size() == frames * channels, label + ": the length is exact (" + std::to_string(decoded->total_frames) + " frames)");
        double worst = 0.0;
        if (decoded->samples.size() == source.samples->size()) {
            for (usize i = 0; i < source.samples->size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(decoded->samples[i]) - (*source.samples)[i]));
        } else {
            worst = 1.0;
        }
        check(worst <= scale, label + ": lossless to the depth (worst error " + std::to_string(worst) + ", allowed " + std::to_string(scale) + ")");
        std::filesystem::remove(path);
    }
} // namespace

int main() {
#if STURDY_AUDIO_HAS_ALAC
    check(EncoderRegistry::global().find(AudioFormat::Alac) != nullptr, "an ALAC encoder is registered");

    // Packet boundaries: shorter than a packet, just under, exactly, just over, many.
    for (const usize frames : {usize{1}, usize{100}, usize{4095}, usize{4096}, usize{4097}, usize{12288}, usize{30001}}) {
        round_trip(2, 44100, frames, SampleFormat::Int16, 1.2e-4, "stereo 16-bit, " + std::to_string(frames) + " frames");
    }
    // Channel counts, with the layouts' channel order checked by the content (each channel has its own tone).
    round_trip(1, 48000, 9000, SampleFormat::Int16, 1.2e-4, "mono 16-bit");
    round_trip(3, 48000, 9000, SampleFormat::Int24, 2e-6, "3 channels 24-bit");
    round_trip(4, 48000, 9000, SampleFormat::Int24, 2e-6, "4 channels 24-bit");
    round_trip(5, 48000, 9000, SampleFormat::Int24, 2e-6, "5 channels 24-bit");
    round_trip(6, 48000, 9000, SampleFormat::Int24, 2e-6, "5.1 24-bit");
    round_trip(7, 48000, 9000, SampleFormat::Int24, 2e-6, "6.1 24-bit");
    round_trip(8, 48000, 9000, SampleFormat::Int24, 2e-6, "7.1 24-bit");
    // Depths and rates.
    round_trip(2, 48000, 9000, SampleFormat::Int32, 1e-5, "stereo 32-bit");
    round_trip(2, 96000, 9000, SampleFormat::Int24, 2e-6, "stereo 96 kHz (the rate is above what the sample entry can hold, so it lives in the cookie)");
    round_trip(2, 192000, 5000, SampleFormat::Int24, 2e-6, "stereo 192 kHz");
    round_trip(2, 8000, 5000, SampleFormat::Int16, 1.2e-4, "stereo 8 kHz");

    // Tags are written and the file starts like an M4A.
    {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "alac_tags.m4a";
        EncodeOptions options;
        options.format = AudioFormat::Alac;
        options.tags = {{"title", "Rain on a tin roof"}, {"artist", "Nobody"}};
        check(encode_buffer(path, make_buffer(2, 44100, 5000, 3), options).has_value(), "a file with tags is written");
        std::ifstream in(path, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        check(bytes.size() > 100 && bytes.substr(4, 8) == "ftypM4A ", "the file begins with an M4A ftyp");
        check(bytes.find("\xA9nam") != std::string::npos && bytes.find("Rain on a tin roof") != std::string::npos && bytes.find("Nobody") != std::string::npos, "the tags are in the file");
        check(decode(path).has_value(), "and the file with tags still decodes");
        // For checking the writer against other players by hand: STURDY_ALAC_KEEP_DIR=/some/dir keeps a copy.
        if (const char *keep = std::getenv("STURDY_ALAC_KEEP_DIR"); keep != nullptr) {
            std::filesystem::copy_file(path, std::filesystem::path(keep) / "tags.m4a", std::filesystem::copy_options::overwrite_existing);
        }
        std::filesystem::remove(path);
    }

    // Streaming in odd blocks gives the same file content as one call.
    {
        const SampleBuffer source = make_buffer(2, 44100, 20000, 5);
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "alac_stream.m4a";
        EncodeOptions options;
        options.format = AudioFormat::Alac;
        options.dither = false;
        auto encoder = open_encoder(path, 2, 44100, options);
        check(encoder.has_value(), "a streaming ALAC encoder opens");
        if (encoder) {
            for (usize at = 0; at < 20000; at += 777) {
                const usize n = std::min<usize>(777, 20000 - at);
                if (!(*encoder)->write(source.samples->data() + at * 2, n)) break;
            }
            check((*encoder)->finish().has_value(), "and finishes");
            const auto decoded = decode(path);
            check(decoded && decoded->total_frames == 20000, "odd block sizes keep every frame");
            // Seeking in the decoded file lands exactly.
            auto seeker = DecoderRegistry::global().open_file(path);
            if (seeker) {
                check((*seeker)->seek(9000), "seeking works");
                std::vector<f32> block(2 * 16);
                const u64 got = (*seeker)->read(block.data(), 16);
                bool same = got == 16;
                for (usize i = 0; same && i < 32; ++i) same = std::fabs(block[i] - (*source.samples)[9000 * 2 + i]) < 1.2e-4;
                check(same, "and the samples there are the right ones");
            }
        }
        std::filesystem::remove(path);
    }

    // Bad requests are refused with a message.
    {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "alac_bad.m4a";
        EncodeOptions options;
        options.format = AudioFormat::Alac;
        const auto too_many = encode_buffer(path, make_buffer(9, 48000, 100, 1), options);
        check(!too_many.has_value(), "nine channels are refused (ALAC carries up to eight)");
        std::filesystem::remove(path);
    }
#else
    std::cerr << "(ALAC is not built into this configuration)\n";
#endif
    return failures == 0 ? 0 : 1;
}
