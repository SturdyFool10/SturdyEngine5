//! Raw `cxx` bindings for the media half of the audio package: file properties, encoding and transcoding, recording, loudness, sound editing, waveform
//! summaries, noise reduction and audio over the network (RTP). The same C++ the C ABI calls. Safe wrappers live in `sturdy::media`.

#[cxx::bridge(namespace = "sturdy_rs::media")]
pub mod ffi {
    /// Format and conversion options for every writer (see `sturdy::media::EncodeOptions`).
    #[derive(Debug, Clone, PartialEq)]
    struct EncodeDesc {
        format: u32,
        sample_format: u32,
        dither: bool,
        variable_bitrate: bool,
        bitrate_bps: u32,
        quality: f32,
        flac_compression: u32,
        opus_application: u32,
        opus_complexity: u32,
        opus_frame_ms: f32,
        sample_rate: u32,
        channels: u32,
        gain: f32,
        tag_keys: Vec<String>,
        tag_values: Vec<String>,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct LoudnessDesc {
        integrated: f64,
        momentary_max: f64,
        short_term_max: f64,
        range: f64,
        sample_peak_db: f64,
        true_peak_db: f64,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct PeakDesc {
        min: f32,
        max: f32,
        rms: f32,
    }

    #[derive(Debug, Clone, PartialEq)]
    struct RtpStreamDesc {
        codec: u32,
        sample_rate: u32,
        channels: u32,
        payload_type: u32,
        packet_ms: f32,
        opus_bitrate_bps: u32,
        opus_frame_ms: f32,
        opus_application: u32,
        name: String,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct RtpStatsDesc {
        packets: u64,
        bytes: u64,
        packets_lost: u64,
        packets_late: u64,
        packets_duplicate: u64,
        packets_reordered: u64,
        packets_invalid: u64,
        concealed_frames: u64,
        jitter_ms: f64,
        round_trip_ms: f64,
        fraction_lost: f32,
        reports: u64,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/media.hpp");
        include!("sturdy_rs/audio.hpp");

        #[namespace = "sturdy_rs::audio"]
        type SystemBox = crate::audio::ffi::SystemBox;
        #[namespace = "sturdy_rs::audio"]
        type SoundObj = crate::audio::ffi::SoundObj;
        #[namespace = "sturdy_rs::audio"]
        type StreamBox = crate::audio::ffi::StreamBox;
        #[namespace = "sturdy_rs::audio"]
        type CaptureBox = crate::audio::ffi::CaptureBox;

        type EncoderObj;
        type RecorderObj;
        type MeterObj;
        type SenderObj;
        type ReceiverObj;
        type NetworkSinkObj;

        /// What a file is, as JSON (codec, channels, rate, length, layout, tags, markers, loop region); fails with the reason.
        fn probe_json(path: &str) -> Result<String>;
        /// The formats this build writes and reads, as JSON.
        fn formats_json() -> String;
        fn encode_options_default() -> EncodeDesc;
        fn transcode(input: &str, output: &str, options: &EncodeDesc) -> Result<()>;
        fn save_sound(sound: &SoundObj, path: &str, options: &EncodeDesc) -> Result<()>;

        fn encoder_open(path: &str, channels: u32, sample_rate: u32, options: &EncodeDesc) -> Result<UniquePtr<EncoderObj>>;
        fn encoder_write(encoder: &EncoderObj, interleaved: &[f32]) -> Result<()>;
        fn encoder_finish(encoder: &EncoderObj) -> Result<()>;

        fn recorder_start_capture(capture: &CaptureBox, path: &str, options: &EncodeDesc) -> Result<UniquePtr<RecorderObj>>;
        fn recorder_start_stream(stream: &StreamBox, path: &str, options: &EncodeDesc) -> Result<UniquePtr<RecorderObj>>;
        fn recorder_pause(recorder: &RecorderObj, paused: bool);
        /// Finishes the file; the recording's error if it failed.
        fn recorder_stop(recorder: &RecorderObj) -> Result<()>;
        fn recorder_frames(recorder: &RecorderObj) -> u64;
        fn recorder_seconds(recorder: &RecorderObj) -> f64;
        fn recorder_failed(recorder: &RecorderObj) -> bool;
        fn recorder_describe(recorder: &RecorderObj) -> String;

        fn sound_read(sound: &SoundObj, start_frame: u64, frames: u64) -> Vec<f32>;
        /// An edit by number (the numbers of `sturdy::media::EditOp`); a new sound.
        fn sound_edit(sound: &SoundObj, operation: u32, a: f64, b: f64) -> Result<UniquePtr<SoundObj>>;
        fn sound_mix(a: &SoundObj, b: &SoundObj, offset_seconds: f64, gain_a: f32, gain_b: f32) -> Result<UniquePtr<SoundObj>>;
        fn sound_concat(a: &SoundObj, b: &SoundObj, crossfade_seconds: f64) -> Result<UniquePtr<SoundObj>>;
        fn sound_reduce_noise(sound: &SoundObj, noise_start_seconds: f64, noise_end_seconds: f64, reduction_db: f32) -> Result<UniquePtr<SoundObj>>;
        fn sound_loudness(sound: &SoundObj) -> LoudnessDesc;
        fn sound_peaks(sound: &SoundObj, start_frame: u64, end_frame: u64, columns: u32, channel: u32) -> Result<Vec<PeakDesc>>;

        fn meter_new(channels: u32, sample_rate: u32) -> Result<UniquePtr<MeterObj>>;
        fn meter_process(meter: &MeterObj, interleaved: &[f32]);
        fn meter_momentary(meter: &MeterObj) -> f64;
        fn meter_short_term(meter: &MeterObj) -> f64;
        fn meter_result(meter: &MeterObj) -> LoudnessDesc;
        fn meter_reset(meter: &MeterObj);

        fn rtp_stream_default() -> RtpStreamDesc;
        fn sender_new(host: &str, port: u16, stream: &RtpStreamDesc, local_port: u16, paced: bool) -> Result<UniquePtr<SenderObj>>;
        fn sender_write(sender: &SenderObj, interleaved: &[f32]) -> bool;
        fn sender_flush(sender: &SenderObj);
        fn sender_stats(sender: &SenderObj) -> RtpStatsDesc;
        fn sender_sdp(sender: &SenderObj) -> String;
        fn sender_describe(sender: &SenderObj) -> String;
        fn receiver_new(bind_address: &str, port: u16, multicast_group: &str, stream: &RtpStreamDesc, engine_rate: u32, jitter_ms: f32, cushion_ms: f32) -> Result<UniquePtr<ReceiverObj>>;
        fn receiver_port(receiver: &ReceiverObj) -> u16;
        fn receiver_stats(receiver: &ReceiverObj) -> RtpStatsDesc;
        /// The received audio as a stream (shared with the receiver).
        fn receiver_stream(receiver: &ReceiverObj) -> UniquePtr<StreamBox>;
        fn receiver_describe(receiver: &ReceiverObj) -> String;
        fn network_sink_start(system: &SystemBox, output: u32, host: &str, port: u16, stream: &RtpStreamDesc) -> Result<UniquePtr<NetworkSinkObj>>;
        fn network_sink_sdp(sink: &NetworkSinkObj) -> String;
        fn network_sink_describe(sink: &NetworkSinkObj) -> String;
    }
}
