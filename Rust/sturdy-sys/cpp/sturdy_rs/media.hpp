// Rust <-> SturdyEngine 5 shim for the media half of the audio package: files, encoding, recording, loudness, editing, noise reduction and RTP. See src/media.rs.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <rust/cxx.h>

#include <Audio/Encode.hpp>
#include <Audio/Loudness.hpp>
#include <Audio/Media.hpp>
#include <Audio/Network.hpp>
#include <Audio/Record.hpp>

#include "sturdy_rs/audio.hpp"

namespace sturdy_rs::media {

    struct EncodeDesc;
    struct LoudnessDesc;
    struct PeakDesc;
    struct RtpStreamDesc;
    struct RtpStatsDesc;

    struct EncoderObj {
        std::unique_ptr<SFT::Audio::AudioEncoder> encoder;
        std::uint32_t channels = 0;
    };
    struct RecorderObj {
        std::unique_ptr<SFT::Audio::AudioRecorder> recorder;
        bool stopped = false;
    };
    struct MeterObj {
        std::unique_ptr<SFT::Audio::LoudnessMeter> meter;
        std::uint32_t channels = 0;
    };
    struct SenderObj {
        std::unique_ptr<SFT::Audio::RtpSender> sender;
        std::uint32_t channels = 0;
    };
    struct ReceiverObj { std::unique_ptr<SFT::Audio::RtpReceiver> receiver; };
    struct NetworkSinkObj { std::unique_ptr<SFT::Audio::NetworkOutputSink> sink; };

    rust::String probe_json(rust::Str path);
    rust::String formats_json();
    EncodeDesc encode_options_default();
    void transcode(rust::Str input, rust::Str output, const EncodeDesc &options);
    void save_sound(const sturdy_rs::audio::SoundObj &sound, rust::Str path, const EncodeDesc &options);

    std::unique_ptr<EncoderObj> encoder_open(rust::Str path, std::uint32_t channels, std::uint32_t sample_rate, const EncodeDesc &options);
    void encoder_write(const EncoderObj &encoder, rust::Slice<const float> interleaved);
    void encoder_finish(const EncoderObj &encoder);

    std::unique_ptr<RecorderObj> recorder_start_capture(const sturdy_rs::audio::CaptureBox &capture, rust::Str path, const EncodeDesc &options);
    std::unique_ptr<RecorderObj> recorder_start_stream(const sturdy_rs::audio::StreamBox &stream, rust::Str path, const EncodeDesc &options);
    void recorder_pause(const RecorderObj &recorder, bool paused);
    void recorder_stop(const RecorderObj &recorder);
    std::uint64_t recorder_frames(const RecorderObj &recorder);
    double recorder_seconds(const RecorderObj &recorder);
    bool recorder_failed(const RecorderObj &recorder);
    rust::String recorder_describe(const RecorderObj &recorder);

    rust::Vec<float> sound_read(const sturdy_rs::audio::SoundObj &sound, std::uint64_t start_frame, std::uint64_t frames);
    std::unique_ptr<sturdy_rs::audio::SoundObj> sound_edit(const sturdy_rs::audio::SoundObj &sound, std::uint32_t operation, double a, double b);
    std::unique_ptr<sturdy_rs::audio::SoundObj> sound_mix(const sturdy_rs::audio::SoundObj &a, const sturdy_rs::audio::SoundObj &b, double offset_seconds, float gain_a, float gain_b);
    std::unique_ptr<sturdy_rs::audio::SoundObj> sound_concat(const sturdy_rs::audio::SoundObj &a, const sturdy_rs::audio::SoundObj &b, double crossfade_seconds);
    std::unique_ptr<sturdy_rs::audio::SoundObj> sound_reduce_noise(const sturdy_rs::audio::SoundObj &sound, double noise_start_seconds, double noise_end_seconds, float reduction_db);
    LoudnessDesc sound_loudness(const sturdy_rs::audio::SoundObj &sound);
    rust::Vec<PeakDesc> sound_peaks(const sturdy_rs::audio::SoundObj &sound, std::uint64_t start_frame, std::uint64_t end_frame, std::uint32_t columns, std::uint32_t channel);

    std::unique_ptr<MeterObj> meter_new(std::uint32_t channels, std::uint32_t sample_rate);
    void meter_process(const MeterObj &meter, rust::Slice<const float> interleaved);
    double meter_momentary(const MeterObj &meter);
    double meter_short_term(const MeterObj &meter);
    LoudnessDesc meter_result(const MeterObj &meter);
    void meter_reset(const MeterObj &meter);

    RtpStreamDesc rtp_stream_default();
    std::unique_ptr<SenderObj> sender_new(rust::Str host, std::uint16_t port, const RtpStreamDesc &stream, std::uint16_t local_port, bool paced);
    bool sender_write(const SenderObj &sender, rust::Slice<const float> interleaved);
    void sender_flush(const SenderObj &sender);
    RtpStatsDesc sender_stats(const SenderObj &sender);
    rust::String sender_sdp(const SenderObj &sender);
    rust::String sender_describe(const SenderObj &sender);
    std::unique_ptr<ReceiverObj> receiver_new(rust::Str bind_address, std::uint16_t port, rust::Str multicast_group, const RtpStreamDesc &stream, std::uint32_t engine_rate,
                                              float jitter_ms, float cushion_ms);
    std::uint16_t receiver_port(const ReceiverObj &receiver);
    RtpStatsDesc receiver_stats(const ReceiverObj &receiver);
    std::unique_ptr<sturdy_rs::audio::StreamBox> receiver_stream(const ReceiverObj &receiver);
    rust::String receiver_describe(const ReceiverObj &receiver);
    std::unique_ptr<NetworkSinkObj> network_sink_start(const sturdy_rs::audio::SystemBox &system, std::uint32_t output, rust::Str host, std::uint16_t port, const RtpStreamDesc &stream);
    rust::String network_sink_sdp(const NetworkSinkObj &sink);
    rust::String network_sink_describe(const NetworkSinkObj &sink);

} // namespace sturdy_rs::media
