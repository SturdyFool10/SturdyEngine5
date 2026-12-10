#include "sturdy_rs/media.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include <Audio/Decoder.hpp>
#include <Audio/Denoise.hpp>
#include <Audio/Edit.hpp>
#include <Audio/Introspect.hpp>
#include <Audio/Media.hpp>
#include <Audio/Waveform.hpp>

// Generated from src/media.rs.
#include "sturdy_rs/media_bridge.h"

namespace sturdy_rs::media {
    namespace {

        namespace A {
            using namespace SFT::Audio;
            using namespace SFT::Audio::edit;
        } // namespace A
        using sturdy_rs::audio::SoundObj;
        using sturdy_rs::audio::StreamBox;

        SFT::UString ustring(rust::Str s) { return SFT::UString::try_from_utf8(std::string_view{s.data(), s.size()}).value_or(SFT::UString{}); }
        std::string std_string(rust::Str s) { return std::string{s.data(), s.size()}; }
        [[noreturn]] void fail(const SFT::UString &message) { throw std::runtime_error(std::string(message.cpp_string_view())); }

        A::EncodeOptions to_options(const EncodeDesc &d) {
            if (d.format > 9 || d.sample_format > 5) throw std::invalid_argument("unknown format or sample format");
            A::EncodeOptions o;
            o.format = static_cast<A::AudioFormat>(d.format);
            o.sample_format = static_cast<A::SampleFormat>(d.sample_format);
            o.dither = d.dither;
            o.variable_bitrate = d.variable_bitrate;
            o.bitrate_bps = d.bitrate_bps;
            o.quality = d.quality;
            o.flac_compression = d.flac_compression;
            o.opus_application = d.opus_application == 1 ? A::OpusApplication::Voice : (d.opus_application == 2 ? A::OpusApplication::LowDelay : A::OpusApplication::Audio);
            o.opus_complexity = d.opus_complexity;
            if (d.opus_frame_ms > 0.0f) o.opus_frame_ms = d.opus_frame_ms;
            o.sample_rate = d.sample_rate;
            o.channels = d.channels;
            o.gain = d.gain > 0.0f ? d.gain : 1.0f;
            if (d.tag_keys.size() != d.tag_values.size()) throw std::invalid_argument("tag_keys and tag_values must pair up");
            for (std::size_t i = 0; i < d.tag_keys.size(); ++i) {
                o.tags.emplace_back(ustring(rust::Str{d.tag_keys[i].data(), d.tag_keys[i].size()}), ustring(rust::Str{d.tag_values[i].data(), d.tag_values[i].size()}));
            }
            return o;
        }

        LoudnessDesc to_desc(const A::LoudnessResult &r) { return LoudnessDesc{r.integrated, r.momentary_max, r.short_term_max, r.range, r.sample_peak_db, r.true_peak_db}; }

        std::unique_ptr<SoundObj> new_sound(const std::shared_ptr<A::SampleBuffer> &buffer) {
            if (!buffer || !buffer->samples) throw std::runtime_error("the operation produced no audio");
            return std::make_unique<SoundObj>(SoundObj{std::const_pointer_cast<const A::SampleBuffer>(buffer)});
        }

        A::StreamDescription to_stream(const RtpStreamDesc &c) {
            if (c.codec > 2 || c.channels == 0 || c.channels > 255 || c.sample_rate < 8000 || c.sample_rate > 384000) {
                throw std::invalid_argument("an RTP stream needs a codec 0..2, 1..255 channels and a sample rate of 8000..384000");
            }
            A::StreamDescription s;
            s.codec = c.codec == 0 ? A::RtpCodec::Pcm16 : (c.codec == 2 ? A::RtpCodec::Opus : A::RtpCodec::Pcm24);
            s.sample_rate = c.sample_rate;
            s.channels = c.channels;
            s.payload_type = static_cast<SFT::u8>(c.payload_type);
            if (c.packet_ms > 0.0f) s.packet_ms = c.packet_ms;
            s.opus_bitrate_bps = c.opus_bitrate_bps;
            if (c.opus_frame_ms > 0.0f) s.opus_frame_ms = c.opus_frame_ms;
            s.opus_application = c.opus_application == 1 ? A::OpusApplication::Voice : (c.opus_application == 2 ? A::OpusApplication::LowDelay : A::OpusApplication::Audio);
            if (!c.name.empty()) s.name = ustring(rust::Str{c.name.data(), c.name.size()});
            s.layout = A::ChannelLayoutInfo::guess(c.channels);
            return s;
        }

        rust::String text(const std::string &s) { return rust::String::lossy(s.data(), s.size()); }

    } // namespace

    rust::String probe_json(rust::Str path) {
        const auto json = A::probe_file_json(std_string(path));
        if (!json) fail(json.error());
        return text(*json);
    }

    rust::String formats_json() { return text(A::formats_json()); }

    EncodeDesc encode_options_default() {
        const A::EncodeOptions d;
        EncodeDesc out{};
        out.format = static_cast<std::uint32_t>(d.format);
        out.sample_format = static_cast<std::uint32_t>(d.sample_format);
        out.dither = d.dither;
        out.variable_bitrate = d.variable_bitrate;
        out.quality = -1.0f;
        out.flac_compression = d.flac_compression;
        out.opus_complexity = d.opus_complexity;
        out.opus_frame_ms = d.opus_frame_ms;
        out.gain = 1.0f;
        return out;
    }

    void transcode(rust::Str input, rust::Str output, const EncodeDesc &options) {
        const auto done = A::transcode(std_string(input), std_string(output), to_options(options));
        if (!done) fail(done.error());
    }

    void save_sound(const SoundObj &sound, rust::Str path, const EncodeDesc &options) {
        const auto done = A::encode_buffer(std_string(path), *sound.buffer, to_options(options));
        if (!done) fail(done.error());
    }

    std::unique_ptr<EncoderObj> encoder_open(rust::Str path, std::uint32_t channels, std::uint32_t sample_rate, const EncodeDesc &options) {
        if (channels == 0 || channels > 255 || sample_rate < 1000 || sample_rate > 768000) throw std::invalid_argument("an encoder needs 1..255 channels and a sample rate");
        auto opened = A::open_encoder(std_string(path), channels, sample_rate, to_options(options));
        if (!opened) fail(opened.error());
        auto obj = std::make_unique<EncoderObj>();
        obj->encoder = std::move(*opened);
        obj->channels = channels;
        return obj;
    }

    void encoder_write(const EncoderObj &encoder, rust::Slice<const float> interleaved) {
        if (!encoder.encoder) throw std::runtime_error("the encoder is finished");
        if (!encoder.encoder->write(interleaved.data(), interleaved.size() / encoder.channels)) fail(encoder.encoder->error());
    }

    void encoder_finish(const EncoderObj &encoder) {
        if (!encoder.encoder) throw std::runtime_error("the encoder is already finished");
        auto &mutable_encoder = const_cast<EncoderObj &>(encoder);
        const auto done = mutable_encoder.encoder->finish();
        mutable_encoder.encoder.reset();
        if (!done) fail(done.error());
    }

    std::unique_ptr<RecorderObj> recorder_start_capture(const sturdy_rs::audio::CaptureBox &capture, rust::Str path, const EncodeDesc &options) {
        auto started = A::AudioRecorder::start(*capture.device, std_string(path), to_options(options));
        // (the device is the one the Rust `Capture` owns)
        if (!started) fail(started.error());
        auto obj = std::make_unique<RecorderObj>();
        obj->recorder = std::move(*started);
        return obj;
    }

    std::unique_ptr<RecorderObj> recorder_start_stream(const StreamBox &stream, rust::Str path, const EncodeDesc &options) {
        auto started = A::AudioRecorder::start(std::shared_ptr<A::LiveSource>(stream.source), std_string(path), to_options(options));
        if (!started) fail(started.error());
        auto obj = std::make_unique<RecorderObj>();
        obj->recorder = std::move(*started);
        return obj;
    }

    void recorder_pause(const RecorderObj &recorder, bool paused) {
        if (recorder.stopped) return;
        if (paused) recorder.recorder->pause();
        else recorder.recorder->resume();
    }

    void recorder_stop(const RecorderObj &recorder) {
        auto &r = const_cast<RecorderObj &>(recorder);
        if (r.stopped) return;
        r.stopped = true;
        const auto done = r.recorder->stop();
        if (!done) fail(done.error());
    }

    std::uint64_t recorder_frames(const RecorderObj &recorder) { return recorder.recorder->frames_recorded(); }
    double recorder_seconds(const RecorderObj &recorder) { return recorder.recorder->seconds_recorded(); }
    bool recorder_failed(const RecorderObj &recorder) { return recorder.recorder->failed(); }
    rust::String recorder_describe(const RecorderObj &recorder) { return text(A::to_json(recorder.recorder->describe())); }

    rust::Vec<float> sound_read(const SoundObj &sound, std::uint64_t start_frame, std::uint64_t frames) {
        rust::Vec<float> out;
        const std::uint64_t total = sound.buffer->frames();
        const std::uint64_t n = start_frame < total ? std::min(frames, total - start_frame) : 0;
        out.reserve(n * sound.buffer->channels);
        for (std::uint64_t i = 0; i < n * sound.buffer->channels; ++i) out.push_back((*sound.buffer->samples)[start_frame * sound.buffer->channels + i]);
        return out;
    }

    std::unique_ptr<SoundObj> sound_edit(const SoundObj &sound, std::uint32_t operation, double a, double b) {
        auto edited = A::apply_edit(*sound.buffer, operation, a, b);
        if (!edited) fail(edited.error());
        return new_sound(*edited);
    }

    std::unique_ptr<SoundObj> sound_mix(const SoundObj &a, const SoundObj &b, double offset_seconds, float gain_a, float gain_b) {
        if (!(offset_seconds >= 0.0)) throw std::invalid_argument("the offset must not be negative");
        return new_sound(A::mix(*a.buffer, *b.buffer, A::frames_at(*a.buffer, offset_seconds), gain_a, gain_b));
    }

    std::unique_ptr<SoundObj> sound_concat(const SoundObj &a, const SoundObj &b, double crossfade_seconds) {
        const std::vector<const A::SampleBuffer *> pair{a.buffer.get(), b.buffer.get()};
        auto joined = A::concat(pair, A::frames_at(*a.buffer, std::max(crossfade_seconds, 0.0)));
        if (!joined) fail(joined.error());
        return new_sound(*joined);
    }

    std::unique_ptr<SoundObj> sound_reduce_noise(const SoundObj &sound, double noise_start_seconds, double noise_end_seconds, float reduction_db) {
        std::shared_ptr<const A::NoiseProfile> profile;
        if (noise_end_seconds > noise_start_seconds) {
            auto learned = A::learn_noise_profile(*sound.buffer, A::frames_at(*sound.buffer, std::max(noise_start_seconds, 0.0)), A::frames_at(*sound.buffer, noise_end_seconds));
            if (!learned) fail(learned.error());
            profile = std::move(*learned);
        }
        auto reduced = A::reduce_noise(*sound.buffer, profile, reduction_db > 0.0f ? reduction_db : 12.0f);
        if (!reduced) fail(reduced.error());
        return new_sound(*reduced);
    }

    LoudnessDesc sound_loudness(const SoundObj &sound) { return to_desc(A::measure_loudness(*sound.buffer)); }

    rust::Vec<PeakDesc> sound_peaks(const SoundObj &sound, std::uint64_t start_frame, std::uint64_t end_frame, std::uint32_t columns, std::uint32_t channel) {
        if (columns == 0 || columns > (1u << 24) || end_frame <= start_frame) throw std::invalid_argument("peaks: need 1..16M columns and a non-empty range");
        if (channel != 0xFFFFFFFFu && channel >= sound.buffer->channels) throw std::out_of_range("no such channel");
        const A::PeakPyramid pyramid = A::PeakPyramid::from_buffer(*sound.buffer);
        rust::Vec<PeakDesc> out;
        for (const A::PeakColumn &c : pyramid.columns(start_frame, end_frame, columns, channel)) out.push_back(PeakDesc{c.min, c.max, c.rms});
        return out;
    }

    std::unique_ptr<MeterObj> meter_new(std::uint32_t channels, std::uint32_t sample_rate) {
        if (channels == 0 || channels > 64 || sample_rate < 8000 || sample_rate > 768000) throw std::invalid_argument("a loudness meter needs 1..64 channels and a sample rate of 8000..768000");
        auto obj = std::make_unique<MeterObj>();
        obj->meter = std::make_unique<A::LoudnessMeter>(channels, sample_rate);
        obj->channels = channels;
        return obj;
    }

    void meter_process(const MeterObj &meter, rust::Slice<const float> interleaved) { meter.meter->process(interleaved.data(), interleaved.size() / meter.channels); }
    double meter_momentary(const MeterObj &meter) { return meter.meter->momentary(); }
    double meter_short_term(const MeterObj &meter) { return meter.meter->short_term(); }
    LoudnessDesc meter_result(const MeterObj &meter) { return to_desc(meter.meter->result()); }
    void meter_reset(const MeterObj &meter) { meter.meter->reset(); }

    RtpStreamDesc rtp_stream_default() {
        const A::StreamDescription d;
        RtpStreamDesc out{};
        out.codec = 1;
        out.sample_rate = d.sample_rate;
        out.channels = d.channels;
        out.payload_type = d.payload_type;
        out.packet_ms = d.packet_ms;
        out.opus_bitrate_bps = d.opus_bitrate_bps;
        out.opus_frame_ms = d.opus_frame_ms;
        return out;
    }

    std::unique_ptr<SenderObj> sender_new(rust::Str host, std::uint16_t port, const RtpStreamDesc &stream, std::uint16_t local_port, bool paced) {
        if (host.size() == 0 || port == 0) throw std::invalid_argument("a destination host and port are required");
        A::RtpSenderConfig config;
        config.destination = {ustring(host), port};
        config.stream = to_stream(stream);
        config.local_port = local_port;
        config.paced = paced;
        auto created = A::RtpSender::create(config);
        if (!created) fail(created.error());
        auto obj = std::make_unique<SenderObj>();
        obj->sender = std::move(*created);
        obj->channels = stream.channels;
        return obj;
    }

    bool sender_write(const SenderObj &sender, rust::Slice<const float> interleaved) { return sender.sender->write(interleaved.data(), interleaved.size() / sender.channels); }
    void sender_flush(const SenderObj &sender) { sender.sender->flush(); }

    RtpStatsDesc sender_stats(const SenderObj &sender) {
        const A::RtpPeerStats peer = sender.sender->peer_stats();
        RtpStatsDesc out{};
        out.packets = sender.sender->packets_sent();
        out.bytes = sender.sender->bytes_sent();
        out.packets_lost = peer.packets_lost > 0 ? static_cast<std::uint64_t>(peer.packets_lost) : 0;
        out.jitter_ms = peer.jitter_ms;
        out.round_trip_ms = peer.round_trip_ms;
        out.fraction_lost = peer.fraction_lost;
        out.reports = peer.reports_received;
        return out;
    }

    rust::String sender_sdp(const SenderObj &sender) { return text(std::string(sender.sender->sdp().cpp_string_view())); }
    rust::String sender_describe(const SenderObj &sender) { return text(A::to_json(sender.sender->describe())); }

    std::unique_ptr<ReceiverObj> receiver_new(rust::Str bind_address, std::uint16_t port, rust::Str multicast_group, const RtpStreamDesc &stream, std::uint32_t engine_rate,
                                              float jitter_ms, float cushion_ms) {
        if (engine_rate < 8000 || engine_rate > 384000) throw std::invalid_argument("an engine rate of 8000..384000 is required");
        A::RtpReceiverConfig config;
        config.stream = to_stream(stream);
        config.port = port;
        if (bind_address.size() > 0) config.bind_address = ustring(bind_address);
        if (multicast_group.size() > 0) config.multicast_group = ustring(multicast_group);
        config.engine_rate = engine_rate;
        if (jitter_ms > 0.0f) config.decoder.jitter_ms = jitter_ms;
        if (cushion_ms >= 0.0f) config.cushion_ms = cushion_ms;
        auto created = A::RtpReceiver::create(config);
        if (!created) fail(created.error());
        auto obj = std::make_unique<ReceiverObj>();
        obj->receiver = std::move(*created);
        return obj;
    }

    std::uint16_t receiver_port(const ReceiverObj &receiver) { return receiver.receiver->port(); }

    RtpStatsDesc receiver_stats(const ReceiverObj &receiver) {
        const A::RtpStats s = receiver.receiver->stats();
        RtpStatsDesc out{};
        out.packets = s.packets_received;
        out.packets_lost = s.packets_lost;
        out.packets_late = s.packets_late;
        out.packets_duplicate = s.packets_duplicate;
        out.packets_reordered = s.packets_reordered;
        out.packets_invalid = s.packets_invalid;
        out.concealed_frames = s.concealed_frames;
        out.jitter_ms = s.jitter_ms;
        out.reports = receiver.receiver->sender_info().reports_received;
        return out;
    }

    std::unique_ptr<StreamBox> receiver_stream(const ReceiverObj &receiver) {
        auto box = std::make_unique<StreamBox>();
        box->source = receiver.receiver->source();
        return box;
    }

    rust::String receiver_describe(const ReceiverObj &receiver) { return text(A::to_json(receiver.receiver->describe())); }

    std::unique_ptr<NetworkSinkObj> network_sink_start(const sturdy_rs::audio::SystemBox &system, std::uint32_t output, rust::Str host, std::uint16_t port, const RtpStreamDesc &stream) {
        if (host.size() == 0 || port == 0) throw std::invalid_argument("a destination host and port are required");
        A::RtpSenderConfig config;
        config.destination = {ustring(host), port};
        config.stream = to_stream(stream);
        auto started = A::NetworkOutputSink::start(*system.world->engine(), output, std::move(config));
        if (!started) fail(started.error());
        auto obj = std::make_unique<NetworkSinkObj>();
        obj->sink = std::move(*started);
        return obj;
    }

    rust::String network_sink_sdp(const NetworkSinkObj &sink) { return text(std::string(sink.sink->sdp().cpp_string_view())); }
    rust::String network_sink_describe(const NetworkSinkObj &sink) { return text(A::to_json(sink.sink->describe())); }

} // namespace sturdy_rs::media
