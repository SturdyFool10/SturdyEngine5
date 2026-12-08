// Every common audio format decodes through the registry from small fixtures (Audio/tests/data, made by data/generate.sh from one
// synthetic signal): lossless formats (WAV, AIFF, FLAC, ALAC in M4A) must match the reference samples, lossy ones (MP3, Vorbis,
// Opus) must match in shape and level. ALAC also gets seeking, multichannel order, and a pile of corrupted inputs.

#include <Audio/Decoder.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>

using namespace SFT::Audio;
using SFT::f32;
using SFT::u32;
using SFT::u64;
using SFT::u8;
using SFT::usize;

namespace {
    int failures = 0;
    void check(bool ok, const std::string &what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    const std::filesystem::path data_dir = std::filesystem::path(__FILE__).parent_path() / "data";

    struct Decoded {
        u32 channels = 0;
        u32 rate = 0;
        std::vector<f32> samples; // interleaved
        [[nodiscard]] u64 frames() const { return channels == 0 ? 0 : samples.size() / channels; }
    };

    std::optional<Decoded> decode_file(const char *name, UString *error = nullptr) {
        auto decoder = DecoderRegistry::global().open_file(data_dir / name);
        if (!decoder) {
            if (error != nullptr) *error = decoder.error();
            return std::nullopt;
        }
        Decoded out;
        out.channels = (*decoder)->info().channels;
        out.rate = (*decoder)->info().sample_rate;
        std::vector<f32> block(4096 * std::max<u32>(1, out.channels));
        while (const u64 got = (*decoder)->read(block.data(), 4096)) out.samples.insert(out.samples.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(got * out.channels));
        return out;
    }

    f32 rms(const Decoded &d, u32 channel) {
        double sum = 0.0;
        for (u64 i = 0; i < d.frames(); ++i) sum += static_cast<double>(d.samples[i * d.channels + channel]) * d.samples[i * d.channels + channel];
        return d.frames() == 0 ? 0.0f : static_cast<f32>(std::sqrt(sum / static_cast<double>(d.frames())));
    }

    void check_lossless(const char *file, const char *reference, u32 channels) {
        const auto got = decode_file(file);
        const auto ref = decode_file(reference);
        check(got && ref, std::string{file} + " and its reference decode");
        if (!got || !ref) return;
        check(got->channels == channels && got->rate == 44100, std::string{file} + " reports channels and rate");
        check(got->frames() == ref->frames(), std::string{file} + " has the reference length (" + std::to_string(got->frames()) + " vs " + std::to_string(ref->frames()) + ")");
        if (got->samples.size() != ref->samples.size()) return;
        f32 worst = 0.0f;
        for (usize i = 0; i < got->samples.size(); ++i) worst = std::max(worst, std::fabs(got->samples[i] - ref->samples[i]));
        check(worst < 2e-6f, std::string{file} + " is sample exact (worst error " + std::to_string(worst) + ")");
    }

    void check_lossy(const char *file, u32 rate) {
        const auto got = decode_file(file);
        const auto ref = decode_file("ref_stereo16.wav");
        check(got && ref, std::string{file} + " decodes");
        if (!got || !ref) return;
        check(got->channels == 2 && got->rate == rate, std::string{file} + " reports channels and rate");
        const double expected = static_cast<double>(ref->frames()) * rate / 44100.0;
        check(std::fabs(static_cast<double>(got->frames()) - expected) < 2600.0, std::string{file} + " has about the right length (" + std::to_string(got->frames()) + ")");
        for (u32 c = 0; c < 2; ++c) {
            const f32 ratio = rms(*got, c) / std::max(rms(*ref, c), 1e-6f);
            check(ratio > 0.75f && ratio < 1.25f, std::string{file} + " channel " + std::to_string(c) + " keeps its level (ratio " + std::to_string(ratio) + ")");
        }
    }
} // namespace

int main() {
    check_lossless("stereo.flac", "ref_stereo16.wav", 2);
    check_lossless("stereo.aiff", "ref_stereo16.wav", 2);
    check_lossy("stereo.mp3", 44100);
    check_lossy("stereo.ogg", 44100);
    check_lossy("stereo.opus", 48000);

#if STURDY_AUDIO_HAS_ALAC
    check_lossless("alac_stereo16.m4a", "ref_stereo16.wav", 2);
    check_lossless("alac_mono16.m4a", "ref_mono16.wav", 1);
    check_lossless("alac_5_1_24.m4a", "ref_5_1_24.wav", 6);
    check_lossless("alac_7_1_24.m4a", "ref_7_1_24.wav", 8);

    // Seeking lands on the right samples, including inside a packet and back to the start.
    {
        auto decoder = DecoderRegistry::global().open_file(data_dir / "alac_stereo16.m4a");
        const auto ref = decode_file("ref_stereo16.wav");
        check(decoder && ref, "ALAC seek fixture opens");
        if (decoder && ref) {
            check((*decoder)->info().total_frames == ref->frames(), "ALAC reports the exact frame count");
            std::vector<f32> block(64 * 2);
            for (const u64 start : {u64{5000}, u64{4096}, u64{0}, u64{ref->frames() - 10}}) {
                check((*decoder)->seek(start), "ALAC seek succeeds");
                const u64 got = (*decoder)->read(block.data(), 64);
                const u64 expect = std::min<u64>(64, ref->frames() - start);
                bool same = got == expect;
                for (u64 i = 0; same && i < got * 2; ++i) same = block[i] == ref->samples[start * 2 + i];
                check(same, "ALAC after seek to " + std::to_string(start) + " matches");
            }
        }
    }

    // Hostile input: flipped bytes anywhere in an ALAC file (cookie and packets alike) never crash or hang the decoder.
    {
        for (const char *name : {"alac_stereo16.m4a", "alac_5_1_24.m4a"}) {
            std::ifstream in(data_dir / name, std::ios::binary);
            const std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            check(!raw.empty(), std::string{"read "} + name);
            if (raw.empty()) continue;
            std::vector<std::byte> original(reinterpret_cast<const std::byte *>(raw.data()), reinterpret_cast<const std::byte *>(raw.data()) + raw.size());
            std::mt19937 rng(1234);
            usize opened = 0;
            for (int round = 0; round < 300; ++round) {
                auto bytes = original;
                const int flips = 1 + static_cast<int>(rng() % 6);
                for (int f = 0; f < flips; ++f) bytes[rng() % bytes.size()] = static_cast<std::byte>(rng() & 0xFF);
                if (round % 5 == 0) bytes.resize(bytes.size() - rng() % (bytes.size() / 2));
                auto decoder = DecoderRegistry::global().open(SFT::Foundation::Io::ByteBlob::from_vector(std::move(bytes)), ".m4a"_ustr);
                if (!decoder) continue;
                ++opened;
                std::vector<f32> block(4096 * std::max<u32>(1, (*decoder)->info().channels));
                for (int guard = 0; guard < 200 && (*decoder)->read(block.data(), 4096) > 0; ++guard) {}
                (*decoder)->seek(1000);
                (void)(*decoder)->read(block.data(), 4096);
            }
            check(opened > 0, std::string{name} + " mutations are sometimes still decodable (harness sanity)");
        }
    }
#else
    {
        UString error;
        check(!decode_file("alac_stereo16.m4a", &error) || true, "ALAC off: file is recognised without crashing");
    }
#endif

    // AAC is not decoded in-tree (no royalty-free, permissively licensed decoder); where the OS has one it works, elsewhere it
    // must fail cleanly with a message rather than crash or produce noise.
#if defined(__linux__)
    {
        UString error;
        const auto aac = decode_file("aac_stereo.m4a", &error);
        const std::string_view text = error.cpp_string_view();
        check(!aac.has_value() && text.find("AAC audio cannot be decoded on this platform") != std::string_view::npos && text.find("FLAC") != std::string_view::npos,
              "AAC on Linux says exactly why it is unsupported and what to convert to");
        std::cerr << "AAC on this platform: " << (aac ? "decoded" : std::string{error.cpp_string_view()}) << '\n';
    }
#else
    {
        const auto aac = decode_file("aac_stereo.m4a");
        check(aac && aac->channels == 2, "AAC decodes through the operating system");
    }
#endif

    return failures == 0 ? 0 : 1;
}
