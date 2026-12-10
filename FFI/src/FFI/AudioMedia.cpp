/// The audio C ABI's media half: file properties, encoding and transcoding, recording, loudness, sound editing, waveform summaries, noise reduction, the
/// network (RTP), device description and the acoustics settings. Everything forwards to the Audio package, the same backend the engine and the Rust
/// bindings use; this file checks arguments and handles and translates types.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <Audio/Acoustics.hpp>
#include <Audio/Decoder.hpp>
#include <Audio/Denoise.hpp>
#include <Audio/Edit.hpp>
#include <Audio/Encode.hpp>
#include <Audio/Introspect.hpp>
#include <Audio/Loudness.hpp>
#include <Audio/Media.hpp>
#include <Audio/Network.hpp>
#include <Audio/Record.hpp>
#include <Audio/Waveform.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/AudioInternal.hpp>

namespace {

    /// The audio package, with its editing operations (`SFT::Audio::edit`) in the same scope.
    namespace A {
        using namespace SFT::Audio;
        using namespace SFT::Audio::edit;
    } // namespace A
    namespace I = SFT::Ffi::audio_internal;

    using SFT::Ffi::HandleKind;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;
    using SFT::u64;

    /// Owns the objects behind one kind of owned handle (the same scheme as Audio.cpp's registries).
    template <class T, HandleKind Kind>
    class Owned {
      public:
        [[nodiscard]] u64 add(std::unique_ptr<T> object) {
            const std::lock_guard lock{mutex_};
            const u64 token = mint_handle(Kind, object.get());
            items_.emplace(token, std::move(object));
            return token;
        }
        [[nodiscard]] SturdyResult get(u64 token, T **out) const noexcept {
            void *pointer = nullptr;
            const SturdyResult result = resolve_handle(token, Kind, &pointer);
            if (result == STURDY_OK) *out = static_cast<T *>(pointer);
            return result;
        }
        [[nodiscard]] SturdyResult release(u64 token) {
            T *object = nullptr;
            if (const SturdyResult result = get(token, &object); result != STURDY_OK) return result;
            revoke_handle(token);
            std::unique_ptr<T> doomed;
            {
                const std::lock_guard lock{mutex_};
                if (const auto it = items_.find(token); it != items_.end()) {
                    doomed = std::move(it->second);
                    items_.erase(it);
                }
            }
            return STURDY_OK; // `doomed` dies here, outside the lock: stopping a recorder or receiver joins its thread
        }

      private:
        mutable std::mutex mutex_;
        std::map<u64, std::unique_ptr<T>> items_;
    };

    struct EncoderBox { std::unique_ptr<A::AudioEncoder> encoder; };
    struct RecorderBox {
        std::unique_ptr<A::AudioRecorder> recorder;
        bool stopped = false;
        SFT::UString result_error;
    };
    struct MeterBox { A::LoudnessMeter meter; };
    struct SenderBox { std::unique_ptr<A::RtpSender> sender; };
    struct ReceiverBox { std::unique_ptr<A::RtpReceiver> receiver; };
    struct NetworkSinkBox { std::unique_ptr<A::NetworkOutputSink> sink; };

    Owned<EncoderBox, HandleKind::AudioEncoder> g_encoders;
    Owned<RecorderBox, HandleKind::AudioRecorder> g_recorders;
    Owned<MeterBox, HandleKind::AudioLoudness> g_meters;
    Owned<SenderBox, HandleKind::AudioRtpSender> g_senders;
    Owned<ReceiverBox, HandleKind::AudioRtpReceiver> g_receivers;
    Owned<NetworkSinkBox, HandleKind::AudioNetworkSink> g_network_sinks;

    [[nodiscard]] SturdyResult from_ustring(const SFT::UString &message, SturdyResult code = STURDY_ERROR_INVALID_ARGUMENT) {
        return set_error(code, std::string(message.cpp_string_view()).c_str());
    }

    [[nodiscard]] SturdyResult need_string(const char *text, const char *what) {
        if (text == nullptr || *text == '\0') return set_error(STURDY_ERROR_INVALID_ARGUMENT, (std::string(what) + " must not be empty").c_str());
        return STURDY_OK;
    }

    SturdyResult to_encode_options(const SturdyAudioEncodeOptions *c, A::EncodeOptions &out) {
        out = {};
        if (c == nullptr) return STURDY_OK;
        if (c->struct_size < sizeof(SturdyAudioEncodeOptions)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioEncodeOptions::struct_size is too small");
        if (static_cast<uint32_t>(c->format) > 9 || static_cast<uint32_t>(c->sample_format) > 5) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown format or sample format");
        out.format = static_cast<A::AudioFormat>(c->format);
        out.sample_format = static_cast<A::SampleFormat>(c->sample_format);
        out.dither = c->dither != 0;
        out.variable_bitrate = c->variable_bitrate != 0;
        out.bitrate_bps = c->bitrate_bps;
        out.quality = c->quality;
        out.flac_compression = c->flac_compression;
        out.opus_application = c->opus_application == 1 ? A::OpusApplication::Voice : (c->opus_application == 2 ? A::OpusApplication::LowDelay : A::OpusApplication::Audio);
        out.opus_complexity = c->opus_complexity;
        if (c->opus_frame_ms > 0.0f) out.opus_frame_ms = c->opus_frame_ms;
        out.sample_rate = c->sample_rate;
        out.channels = c->channels;
        out.gain = c->gain > 0.0f ? c->gain : 1.0f;
        if (c->tag_count > 0) {
            if (c->tag_keys == nullptr || c->tag_values == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "tag_keys and tag_values must hold tag_count entries");
            for (uint32_t i = 0; i < c->tag_count; ++i) {
                if (c->tag_keys[i] == nullptr || c->tag_values[i] == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a tag key or value is null");
                out.tags.emplace_back(SFT::UString::from_c_str(c->tag_keys[i]), SFT::UString::from_c_str(c->tag_values[i]));
            }
        }
        return STURDY_OK;
    }

    void fill_loudness(const A::LoudnessResult &r, SturdyAudioLoudness *out) {
        out->integrated = r.integrated;
        out->momentary_max = r.momentary_max;
        out->short_term_max = r.short_term_max;
        out->range = r.range;
        out->sample_peak_db = r.sample_peak_db;
        out->true_peak_db = r.true_peak_db;
    }

    /// A new sound from an edit's result.
    SturdyResult hand_out_sound(const std::shared_ptr<A::SampleBuffer> &buffer, SturdySound *out) {
        if (!buffer || !buffer->samples) return set_error(STURDY_ERROR_INTERNAL, "the operation produced no audio");
        *out = I::new_sound(buffer);
        return STURDY_OK;
    }

    A::StreamDescription to_stream(const SturdyAudioRtpStream &c) {
        A::StreamDescription s;
        s.codec = c.codec == STURDY_AUDIO_RTP_PCM16 ? A::RtpCodec::Pcm16 : (c.codec == STURDY_AUDIO_RTP_OPUS ? A::RtpCodec::Opus : A::RtpCodec::Pcm24);
        s.sample_rate = c.sample_rate;
        s.channels = c.channels;
        s.payload_type = static_cast<SFT::u8>(c.payload_type);
        if (c.packet_ms > 0.0f) s.packet_ms = c.packet_ms;
        s.opus_bitrate_bps = c.opus_bitrate_bps;
        if (c.opus_frame_ms > 0.0f) s.opus_frame_ms = c.opus_frame_ms;
        s.opus_application = c.opus_application == 1 ? A::OpusApplication::Voice : (c.opus_application == 2 ? A::OpusApplication::LowDelay : A::OpusApplication::Audio);
        if (c.name != nullptr && *c.name != '\0') s.name = SFT::UString::from_c_str(c.name);
        s.layout = A::ChannelLayoutInfo::guess(c.channels);
        return s;
    }

    SturdyResult check_stream(const SturdyAudioRtpStream *stream) {
        if (stream == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "stream must not be null");
        if (stream->struct_size < sizeof(SturdyAudioRtpStream)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioRtpStream::struct_size is too small");
        if (static_cast<uint32_t>(stream->codec) > 2 || stream->channels == 0 || stream->channels > 255 || stream->sample_rate < 8000 || stream->sample_rate > 384000) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "an RTP stream needs a codec 0..2, 1..255 channels and a sample rate of 8000..384000");
        }
        return STURDY_OK;
    }

    void fill_receive_stats(const A::RtpStats &s, SturdyAudioRtpStats *out) {
        out->packets = s.packets_received;
        out->packets_lost = s.packets_lost;
        out->packets_late = s.packets_late;
        out->packets_duplicate = s.packets_duplicate;
        out->packets_reordered = s.packets_reordered;
        out->packets_invalid = s.packets_invalid;
        out->concealed_frames = s.concealed_frames;
        out->jitter_ms = s.jitter_ms;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_audio_encode_options_init(SturdyAudioEncodeOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "options must not be null");
        const A::EncodeOptions d;
        *options = {};
        options->struct_size = sizeof(SturdyAudioEncodeOptions);
        options->format = STURDY_AUDIO_FORMAT_WAV;
        options->sample_format = STURDY_AUDIO_SAMPLE_I16;
        options->dither = d.dither ? 1 : 0;
        options->variable_bitrate = d.variable_bitrate ? 1 : 0;
        options->quality = -1.0f;
        options->flac_compression = d.flac_compression;
        options->opus_application = 0;
        options->opus_complexity = d.opus_complexity;
        options->opus_frame_ms = d.opus_frame_ms;
        options->gain = 1.0f;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_formats_json(char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult { return copy_string_out(A::formats_json(), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_probe_json(const char *path, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = need_string(path, "path"); result != STURDY_OK) return result;
        const auto json = A::probe_file_json(path);
        if (!json) return from_ustring(json.error(), STURDY_ERROR_NOT_AVAILABLE);
        return copy_string_out(*json, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_transcode(const char *input_path, const char *output_path, const SturdyAudioEncodeOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = need_string(input_path, "input_path"); result != STURDY_OK) return result;
        if (const SturdyResult result = need_string(output_path, "output_path"); result != STURDY_OK) return result;
        A::EncodeOptions encode;
        if (const SturdyResult result = to_encode_options(options, encode); result != STURDY_OK) return result;
        const auto done = A::transcode(input_path, output_path, std::move(encode));
        return done ? STURDY_OK : from_ustring(done.error(), STURDY_ERROR_NOT_AVAILABLE);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_save(SturdySound sound, const char *path, const SturdyAudioEncodeOptions *options) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        if (const SturdyResult result = need_string(path, "path"); result != STURDY_OK) return result;
        A::EncodeOptions encode;
        if (const SturdyResult result = to_encode_options(options, encode); result != STURDY_OK) return result;
        const auto done = A::encode_buffer(path, *buffer, std::move(encode));
        return done ? STURDY_OK : from_ustring(done.error(), STURDY_ERROR_NOT_AVAILABLE);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_open(const char *path, uint32_t channels, uint32_t sample_rate, const SturdyAudioEncodeOptions *options,
                                                       SturdyAudioEncoder *out_encoder) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = need_string(path, "path"); result != STURDY_OK) return result;
        if (out_encoder == nullptr || channels == 0 || channels > 255 || sample_rate < 1000 || sample_rate > 768000) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "an encoder needs a path, 1..255 channels, a sample rate and an output handle");
        }
        A::EncodeOptions encode;
        if (const SturdyResult result = to_encode_options(options, encode); result != STURDY_OK) return result;
        auto opened = A::open_encoder(path, channels, sample_rate, encode);
        if (!opened) return from_ustring(opened.error(), STURDY_ERROR_NOT_AVAILABLE);
        auto box = std::make_unique<EncoderBox>();
        box->encoder = std::move(*opened);
        out_encoder->token = g_encoders.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_write(SturdyAudioEncoder encoder, const float *interleaved, uint64_t frames) {
    return guarded([&]() -> SturdyResult {
        EncoderBox *box = nullptr;
        if (const SturdyResult result = g_encoders.get(encoder.token, &box); result != STURDY_OK) return result;
        if (!box->encoder) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the encoder is finished");
        if (frames > 0 && interleaved == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "interleaved must not be null");
        if (!box->encoder->write(interleaved, static_cast<size_t>(frames))) return from_ustring(box->encoder->error(), STURDY_ERROR_NOT_AVAILABLE);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_finish(SturdyAudioEncoder encoder) {
    return guarded([&]() -> SturdyResult {
        EncoderBox *box = nullptr;
        if (const SturdyResult result = g_encoders.get(encoder.token, &box); result != STURDY_OK) return result;
        if (!box->encoder) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the encoder is already finished");
        const auto done = box->encoder->finish();
        box->encoder.reset();
        return done ? STURDY_OK : from_ustring(done.error(), STURDY_ERROR_NOT_AVAILABLE);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_release(SturdyAudioEncoder encoder) {
    return guarded([&]() -> SturdyResult { return g_encoders.release(encoder.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_start_capture(SturdyAudioCapture capture, const char *path, const SturdyAudioEncodeOptions *options,
                                                                 SturdyAudioRecorder *out_recorder) {
    return guarded([&]() -> SturdyResult {
        A::CaptureDevice *device = nullptr;
        if (const SturdyResult result = I::capture(capture, &device); result != STURDY_OK) return result;
        if (const SturdyResult result = need_string(path, "path"); result != STURDY_OK) return result;
        if (out_recorder == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_recorder must not be null");
        A::EncodeOptions encode;
        if (const SturdyResult result = to_encode_options(options, encode); result != STURDY_OK) return result;
        auto started = A::AudioRecorder::start(*device, path, encode);
        if (!started) return from_ustring(started.error(), STURDY_ERROR_NOT_AVAILABLE);
        auto box = std::make_unique<RecorderBox>();
        box->recorder = std::move(*started);
        out_recorder->token = g_recorders.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_start_stream(SturdyAudioStream stream, const char *path, const SturdyAudioEncodeOptions *options,
                                                                SturdyAudioRecorder *out_recorder) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<A::LiveSource> source;
        if (const SturdyResult result = I::stream(stream, &source); result != STURDY_OK) return result;
        if (const SturdyResult result = need_string(path, "path"); result != STURDY_OK) return result;
        if (out_recorder == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_recorder must not be null");
        A::EncodeOptions encode;
        if (const SturdyResult result = to_encode_options(options, encode); result != STURDY_OK) return result;
        auto started = A::AudioRecorder::start(std::move(source), path, encode);
        if (!started) return from_ustring(started.error(), STURDY_ERROR_NOT_AVAILABLE);
        auto box = std::make_unique<RecorderBox>();
        box->recorder = std::move(*started);
        out_recorder->token = g_recorders.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_pause(SturdyAudioRecorder recorder, SturdyBool paused) {
    return guarded([&]() -> SturdyResult {
        RecorderBox *box = nullptr;
        if (const SturdyResult result = g_recorders.get(recorder.token, &box); result != STURDY_OK) return result;
        if (box->stopped) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the recorder is stopped");
        if (paused != 0) box->recorder->pause();
        else box->recorder->resume();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_stop(SturdyAudioRecorder recorder) {
    return guarded([&]() -> SturdyResult {
        RecorderBox *box = nullptr;
        if (const SturdyResult result = g_recorders.get(recorder.token, &box); result != STURDY_OK) return result;
        if (box->stopped) return box->result_error.empty() ? STURDY_OK : from_ustring(box->result_error, STURDY_ERROR_NOT_AVAILABLE);
        box->stopped = true;
        const auto done = box->recorder->stop();
        if (!done) {
            box->result_error = done.error();
            return from_ustring(done.error(), STURDY_ERROR_NOT_AVAILABLE);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_status(SturdyAudioRecorder recorder, uint64_t *out_frames, double *out_seconds, SturdyBool *out_failed) {
    return guarded([&]() -> SturdyResult {
        RecorderBox *box = nullptr;
        if (const SturdyResult result = g_recorders.get(recorder.token, &box); result != STURDY_OK) return result;
        if (out_frames != nullptr) *out_frames = box->recorder->frames_recorded();
        if (out_seconds != nullptr) *out_seconds = box->recorder->seconds_recorded();
        if (out_failed != nullptr) *out_failed = box->recorder->failed() ? 1 : 0;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_describe_json(SturdyAudioRecorder recorder, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        RecorderBox *box = nullptr;
        if (const SturdyResult result = g_recorders.get(recorder.token, &box); result != STURDY_OK) return result;
        return copy_string_out(A::to_json(box->recorder->describe()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_release(SturdyAudioRecorder recorder) {
    return guarded([&]() -> SturdyResult { return g_recorders.release(recorder.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_create(uint32_t channels, uint32_t sample_rate, const float *interleaved, uint64_t frames, SturdySound *out_sound) {
    return guarded([&]() -> SturdyResult {
        if (out_sound == nullptr || channels == 0 || channels > 255 || sample_rate == 0 || (frames > 0 && interleaved == nullptr)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a sound needs 1..255 channels, a sample rate and samples");
        }
        auto buffer = std::make_shared<A::SampleBuffer>();
        buffer->channels = channels;
        buffer->sample_rate = sample_rate;
        buffer->samples = std::make_shared<std::vector<float>>(interleaved, interleaved + frames * channels);
        *out_sound = I::new_sound(std::move(buffer));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_info(SturdySound sound, uint32_t *out_channels, uint32_t *out_sample_rate, uint64_t *out_frames) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        if (out_channels != nullptr) *out_channels = buffer->channels;
        if (out_sample_rate != nullptr) *out_sample_rate = buffer->sample_rate;
        if (out_frames != nullptr) *out_frames = buffer->frames();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_read(SturdySound sound, uint64_t start_frame, float *out, uint64_t frames, uint64_t *out_frames) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        const uint64_t total = buffer->frames();
        const uint64_t available = start_frame < total ? std::min(frames, total - start_frame) : 0;
        if (out_frames != nullptr) *out_frames = available;
        if (out == nullptr || available == 0) return STURDY_OK;
        std::copy_n(buffer->samples->begin() + static_cast<std::ptrdiff_t>(start_frame * buffer->channels), available * buffer->channels, out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_loudness(SturdySound sound, SturdyAudioLoudness *out_loudness) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        if (out_loudness == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_loudness must not be null");
        fill_loudness(A::measure_loudness(*buffer), out_loudness);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_create(uint32_t channels, uint32_t sample_rate, SturdyAudioLoudnessMeter *out_meter) {
    return guarded([&]() -> SturdyResult {
        if (out_meter == nullptr || channels == 0 || channels > 64 || sample_rate < 8000 || sample_rate > 768000) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a loudness meter needs 1..64 channels and a sample rate of 8000..768000");
        }
        out_meter->token = g_meters.add(std::make_unique<MeterBox>(MeterBox{A::LoudnessMeter(channels, sample_rate)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_process(SturdyAudioLoudnessMeter meter, const float *interleaved, uint64_t frames) {
    return guarded([&]() -> SturdyResult {
        MeterBox *box = nullptr;
        if (const SturdyResult result = g_meters.get(meter.token, &box); result != STURDY_OK) return result;
        if (frames > 0 && interleaved == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "interleaved must not be null");
        box->meter.process(interleaved, static_cast<size_t>(frames));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_read(SturdyAudioLoudnessMeter meter, double *out_momentary, double *out_short_term, SturdyAudioLoudness *out_result) {
    return guarded([&]() -> SturdyResult {
        MeterBox *box = nullptr;
        if (const SturdyResult result = g_meters.get(meter.token, &box); result != STURDY_OK) return result;
        if (out_momentary != nullptr) *out_momentary = box->meter.momentary();
        if (out_short_term != nullptr) *out_short_term = box->meter.short_term();
        if (out_result != nullptr) fill_loudness(box->meter.result(), out_result);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_reset(SturdyAudioLoudnessMeter meter) {
    return guarded([&]() -> SturdyResult {
        MeterBox *box = nullptr;
        if (const SturdyResult result = g_meters.get(meter.token, &box); result != STURDY_OK) return result;
        box->meter.reset();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_release(SturdyAudioLoudnessMeter meter) {
    return guarded([&]() -> SturdyResult { return g_meters.release(meter.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_peaks(SturdySound sound, uint64_t start_frame, uint64_t end_frame, uint32_t columns, uint32_t channel, SturdyAudioPeak *out) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        if (out == nullptr || columns == 0 || columns > (1u << 24) || end_frame <= start_frame) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "peaks: need 1..16M columns, a non-empty range and an output");
        if (channel != 0xFFFFFFFFu && channel >= buffer->channels) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such channel");
        const A::PeakPyramid pyramid = A::PeakPyramid::from_buffer(*buffer);
        const std::vector<A::PeakColumn> result = pyramid.columns(start_frame, end_frame, columns, channel);
        for (uint32_t i = 0; i < columns && i < result.size(); ++i) out[i] = SturdyAudioPeak{result[i].min, result[i].max, result[i].rms};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_edit(SturdySound sound, SturdyAudioEditOp operation, double a, double b, SturdySound *out_sound) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        if (out_sound == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_sound must not be null");
        // The same operations and argument checks for every front end (Audio/Media.hpp).
        auto edited = A::apply_edit(*buffer, static_cast<uint32_t>(operation), a, b);
        if (!edited) return from_ustring(edited.error());
        return hand_out_sound(*edited, out_sound);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_mix(SturdySound a, SturdySound b, double offset_seconds, float gain_a, float gain_b, SturdySound *out_sound) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> first, second;
        if (const SturdyResult result = I::sound(a, &first); result != STURDY_OK) return result;
        if (const SturdyResult result = I::sound(b, &second); result != STURDY_OK) return result;
        if (out_sound == nullptr || !(offset_seconds >= 0.0)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_sound must not be null and the offset not negative");
        return hand_out_sound(A::mix(*first, *second, A::frames_at(*first, offset_seconds), gain_a, gain_b), out_sound);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_concat(const SturdySound *sounds, uint32_t count, double crossfade_seconds, SturdySound *out_sound) {
    return guarded([&]() -> SturdyResult {
        if (sounds == nullptr || count == 0 || out_sound == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "concat needs sounds and an output");
        std::vector<std::shared_ptr<const A::SampleBuffer>> held(count);
        std::vector<const A::SampleBuffer *> pointers(count);
        for (uint32_t i = 0; i < count; ++i) {
            if (const SturdyResult result = I::sound(sounds[i], &held[i]); result != STURDY_OK) return result;
            pointers[i] = held[i].get();
        }
        auto joined = A::concat(pointers, A::frames_at(*held[0], std::max(crossfade_seconds, 0.0)));
        if (!joined) return from_ustring(joined.error());
        return hand_out_sound(*joined, out_sound);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_reduce_noise(SturdySound sound, double noise_start_seconds, double noise_end_seconds, float reduction_db, SturdySound *out_sound) {
    return guarded([&]() -> SturdyResult {
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult result = I::sound(sound, &buffer); result != STURDY_OK) return result;
        if (out_sound == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_sound must not be null");
        std::shared_ptr<const A::NoiseProfile> profile;
        if (noise_end_seconds > noise_start_seconds) {
            auto learned = A::learn_noise_profile(*buffer, A::frames_at(*buffer, std::max(noise_start_seconds, 0.0)), A::frames_at(*buffer, noise_end_seconds));
            if (!learned) return from_ustring(learned.error());
            profile = std::move(*learned);
        }
        auto reduced = A::reduce_noise(*buffer, profile, reduction_db > 0.0f ? reduction_db : 12.0f);
        if (!reduced) return from_ustring(reduced.error());
        return hand_out_sound(*reduced, out_sound);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_stream_init(SturdyAudioRtpStream *stream) {
    return guarded([&]() -> SturdyResult {
        if (stream == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "stream must not be null");
        const A::StreamDescription d;
        *stream = {};
        stream->struct_size = sizeof(SturdyAudioRtpStream);
        stream->codec = STURDY_AUDIO_RTP_PCM24;
        stream->sample_rate = d.sample_rate;
        stream->channels = d.channels;
        stream->payload_type = d.payload_type;
        stream->packet_ms = d.packet_ms;
        stream->opus_bitrate_bps = d.opus_bitrate_bps;
        stream->opus_frame_ms = d.opus_frame_ms;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_create(const char *host, uint16_t port, const SturdyAudioRtpStream *stream, uint16_t local_port, SturdyBool paced,
                                                            SturdyAudioRtpSender *out_sender) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_stream(stream); result != STURDY_OK) return result;
        if (const SturdyResult result = need_string(host, "host"); result != STURDY_OK) return result;
        if (port == 0 || out_sender == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a destination port and an output handle are required");
        A::RtpSenderConfig config;
        config.destination = {SFT::UString::from_c_str(host), port};
        config.stream = to_stream(*stream);
        config.local_port = local_port;
        config.paced = paced != 0;
        auto created = A::RtpSender::create(config);
        if (!created) return from_ustring(created.error(), STURDY_ERROR_NOT_AVAILABLE);
        auto box = std::make_unique<SenderBox>();
        box->sender = std::move(*created);
        out_sender->token = g_senders.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_write(SturdyAudioRtpSender sender, const float *interleaved, uint64_t frames) {
    return guarded([&]() -> SturdyResult {
        SenderBox *box = nullptr;
        if (const SturdyResult result = g_senders.get(sender.token, &box); result != STURDY_OK) return result;
        if (frames > 0 && interleaved == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "interleaved must not be null");
        return box->sender->write(interleaved, static_cast<size_t>(frames)) ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the stream could not send (socket error or encoder failure)");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_flush(SturdyAudioRtpSender sender) {
    return guarded([&]() -> SturdyResult {
        SenderBox *box = nullptr;
        if (const SturdyResult result = g_senders.get(sender.token, &box); result != STURDY_OK) return result;
        box->sender->flush();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_stats(SturdyAudioRtpSender sender, SturdyAudioRtpStats *out_stats) {
    return guarded([&]() -> SturdyResult {
        SenderBox *box = nullptr;
        if (const SturdyResult result = g_senders.get(sender.token, &box); result != STURDY_OK) return result;
        if (out_stats == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_stats must not be null");
        const A::RtpPeerStats peer = box->sender->peer_stats();
        *out_stats = {};
        out_stats->packets = box->sender->packets_sent();
        out_stats->bytes = box->sender->bytes_sent();
        out_stats->packets_lost = peer.packets_lost > 0 ? static_cast<uint64_t>(peer.packets_lost) : 0;
        out_stats->jitter_ms = peer.jitter_ms;
        out_stats->round_trip_ms = peer.round_trip_ms;
        out_stats->fraction_lost = peer.fraction_lost;
        out_stats->reports = peer.reports_received;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_sdp(SturdyAudioRtpSender sender, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SenderBox *box = nullptr;
        if (const SturdyResult result = g_senders.get(sender.token, &box); result != STURDY_OK) return result;
        return copy_string_out(box->sender->sdp().cpp_string_view(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_describe_json(SturdyAudioRtpSender sender, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SenderBox *box = nullptr;
        if (const SturdyResult result = g_senders.get(sender.token, &box); result != STURDY_OK) return result;
        return copy_string_out(A::to_json(box->sender->describe()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_release(SturdyAudioRtpSender sender) {
    return guarded([&]() -> SturdyResult { return g_senders.release(sender.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_create(const char *bind_address, uint16_t port, const char *multicast_group, const SturdyAudioRtpStream *stream,
                                                              uint32_t engine_rate, float jitter_ms, float cushion_ms, SturdyAudioRtpReceiver *out_receiver) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_stream(stream); result != STURDY_OK) return result;
        if (out_receiver == nullptr || engine_rate < 8000 || engine_rate > 384000) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a receiver needs an output handle and an engine rate of 8000..384000");
        A::RtpReceiverConfig config;
        config.stream = to_stream(*stream);
        config.port = port;
        if (bind_address != nullptr && *bind_address != '\0') config.bind_address = SFT::UString::from_c_str(bind_address);
        if (multicast_group != nullptr && *multicast_group != '\0') config.multicast_group = SFT::UString::from_c_str(multicast_group);
        config.engine_rate = engine_rate;
        if (jitter_ms > 0.0f) config.decoder.jitter_ms = jitter_ms;
        if (cushion_ms >= 0.0f) config.cushion_ms = cushion_ms;
        auto created = A::RtpReceiver::create(config);
        if (!created) return from_ustring(created.error(), STURDY_ERROR_NOT_AVAILABLE);
        auto box = std::make_unique<ReceiverBox>();
        box->receiver = std::move(*created);
        out_receiver->token = g_receivers.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_stream(SturdyAudioRtpReceiver receiver, SturdyAudioStream *out_stream) {
    return guarded([&]() -> SturdyResult {
        ReceiverBox *box = nullptr;
        if (const SturdyResult result = g_receivers.get(receiver.token, &box); result != STURDY_OK) return result;
        if (out_stream == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_stream must not be null");
        *out_stream = I::new_stream(box->receiver->source());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_port(SturdyAudioRtpReceiver receiver, uint16_t *out_port) {
    return guarded([&]() -> SturdyResult {
        ReceiverBox *box = nullptr;
        if (const SturdyResult result = g_receivers.get(receiver.token, &box); result != STURDY_OK) return result;
        if (out_port == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_port must not be null");
        *out_port = box->receiver->port();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_stats(SturdyAudioRtpReceiver receiver, SturdyAudioRtpStats *out_stats) {
    return guarded([&]() -> SturdyResult {
        ReceiverBox *box = nullptr;
        if (const SturdyResult result = g_receivers.get(receiver.token, &box); result != STURDY_OK) return result;
        if (out_stats == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_stats must not be null");
        *out_stats = {};
        fill_receive_stats(box->receiver->stats(), out_stats);
        out_stats->reports = box->receiver->sender_info().reports_received;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_describe_json(SturdyAudioRtpReceiver receiver, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        ReceiverBox *box = nullptr;
        if (const SturdyResult result = g_receivers.get(receiver.token, &box); result != STURDY_OK) return result;
        return copy_string_out(A::to_json(box->receiver->describe()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_release(SturdyAudioRtpReceiver receiver) {
    return guarded([&]() -> SturdyResult { return g_receivers.release(receiver.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_start(SturdyEngine engine, uint32_t output, const char *host, uint16_t port, const SturdyAudioRtpStream *stream,
                                                             SturdyAudioNetworkSink *out_sink) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *world = nullptr;
        if (const SturdyResult result = I::world(engine, &world); result != STURDY_OK) return result;
        if (const SturdyResult result = check_stream(stream); result != STURDY_OK) return result;
        if (const SturdyResult result = need_string(host, "host"); result != STURDY_OK) return result;
        if (port == 0 || out_sink == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a destination port and an output handle are required");
        A::RtpSenderConfig config;
        config.destination = {SFT::UString::from_c_str(host), port};
        config.stream = to_stream(*stream);
        auto started = A::NetworkOutputSink::start(*world->engine(), output, std::move(config));
        if (!started) return from_ustring(started.error(), STURDY_ERROR_NOT_AVAILABLE);
        auto box = std::make_unique<NetworkSinkBox>();
        box->sink = std::move(*started);
        out_sink->token = g_network_sinks.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_sdp(SturdyAudioNetworkSink sink, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        NetworkSinkBox *box = nullptr;
        if (const SturdyResult result = g_network_sinks.get(sink.token, &box); result != STURDY_OK) return result;
        return copy_string_out(box->sink->sdp().cpp_string_view(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_describe_json(SturdyAudioNetworkSink sink, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        NetworkSinkBox *box = nullptr;
        if (const SturdyResult result = g_network_sinks.get(sink.token, &box); result != STURDY_OK) return result;
        return copy_string_out(A::to_json(box->sink->describe()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_stop(SturdyAudioNetworkSink sink) {
    return guarded([&]() -> SturdyResult { return g_network_sinks.release(sink.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_device_describe_json(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *world = nullptr;
        if (const SturdyResult result = I::world(engine, &world); result != STURDY_OK) return result;
        if (const A::DeviceSink *device = world->device(); device != nullptr) return copy_string_out(A::to_json(device->describe()), buffer, capacity, out_length);
        return copy_string_out("{\"kind\":\"device_sink\",\"name\":\"none\",\"details\":[]}", buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_acoustics_settings_init(SturdyAudioAcousticsSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings must not be null");
        const A::RaycastAcousticsSettings d;
        *settings = {};
        settings->struct_size = sizeof(SturdyAudioAcousticsSettings);
        settings->max_distance = d.max_distance;
        settings->muffling_enabled = d.muffling.enabled ? 1 : 0;
        settings->muffling_strength = d.muffling.strength;
        settings->muffling_min_cutoff_hz = d.muffling.min_cutoff_hz;
        settings->muffling_max_cutoff_hz = d.muffling.max_cutoff_hz;
        settings->occlusion_rays = d.muffling.occlusion_rays;
        settings->diffraction_probes = d.muffling.diffraction_probes;
        settings->directionality_enabled = d.directionality.enabled ? 1 : 0;
        settings->directionality_bounce_blend = d.directionality.bounce_blend;
        settings->propagation_enabled = d.propagation.enabled ? 1 : 0;
        settings->speed_of_sound = d.propagation.speed_of_sound;
        settings->delay_scale = d.propagation.delay_scale;
        settings->max_delay_seconds = d.propagation.max_delay_seconds;
        settings->bounces_enabled = d.bounces.enabled ? 1 : 0;
        settings->bounce_rays = d.bounces.rays;
        settings->max_bounces = d.bounces.max_bounces;
        settings->bounce_gain = d.bounces.gain;
        settings->specular_paths = d.bounces.specular_paths ? 1 : 0;
        settings->reverb_enabled = d.reverb.enabled ? 1 : 0;
        settings->room_rays = d.reverb.room_rays;
        settings->rt60_scale = d.reverb.rt60_scale;
        settings->send_scale = d.reverb.send_scale;
        settings->doppler_mode = static_cast<uint32_t>(d.doppler.mode);
        settings->doppler_factor = d.doppler.factor;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_acoustics_configure(SturdyEngine engine, const SturdyAudioAcousticsSettings *settings) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *world = nullptr;
        if (const SturdyResult result = I::world(engine, &world); result != STURDY_OK) return result;
        if (settings == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings must not be null");
        if (settings->struct_size < sizeof(SturdyAudioAcousticsSettings)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioAcousticsSettings::struct_size is too small");
        if (settings->doppler_mode > 2 || !(settings->speed_of_sound > 50.0f) || !(settings->max_distance > 0.0f)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "acoustics settings out of range (doppler_mode 0..2, a positive speed of sound and maximum distance)");
        }
        if (!world->has_acoustics()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "acoustics are not enabled (call sturdy_audio_enable_acoustics first)");
        bool applied = false;
        world->edit_acoustics([&](A::AcousticsProvider &provider) {
            auto *raycast = dynamic_cast<A::RaycastAcoustics *>(&provider);
            if (raycast == nullptr) return;
            A::RaycastAcousticsSettings s = raycast->settings();
            s.max_distance = settings->max_distance;
            s.muffling.enabled = settings->muffling_enabled != 0;
            s.muffling.strength = settings->muffling_strength;
            s.muffling.min_cutoff_hz = settings->muffling_min_cutoff_hz;
            s.muffling.max_cutoff_hz = settings->muffling_max_cutoff_hz;
            s.muffling.occlusion_rays = settings->occlusion_rays;
            s.muffling.diffraction_probes = settings->diffraction_probes;
            s.directionality.enabled = settings->directionality_enabled != 0;
            s.directionality.bounce_blend = settings->directionality_bounce_blend;
            s.propagation.enabled = settings->propagation_enabled != 0;
            s.propagation.speed_of_sound = settings->speed_of_sound;
            s.propagation.delay_scale = settings->delay_scale;
            s.propagation.max_delay_seconds = settings->max_delay_seconds;
            s.bounces.enabled = settings->bounces_enabled != 0;
            s.bounces.rays = settings->bounce_rays;
            s.bounces.max_bounces = settings->max_bounces;
            s.bounces.gain = settings->bounce_gain;
            s.bounces.specular_paths = settings->specular_paths != 0;
            s.reverb.enabled = settings->reverb_enabled != 0;
            s.reverb.room_rays = settings->room_rays;
            s.reverb.rt60_scale = settings->rt60_scale;
            s.reverb.send_scale = settings->send_scale;
            s.doppler.mode = static_cast<A::DopplerMode>(settings->doppler_mode);
            s.doppler.factor = settings->doppler_factor;
            raycast->set_settings(s);
            applied = true;
        });
        return applied ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "the acoustics provider is not the engine's raytraced one");
    });
}

} // extern "C"
