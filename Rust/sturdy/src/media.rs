//! Files, encoding, recording, loudness, sound editing and audio over the network: the media half of the audio package, running the same C++ the
//! engine and the C ABI use.
//!
//! * [`probe`] says what a file is without decoding it; [`formats`] lists what this build reads and writes.
//! * [`EncodeOptions`] describe an output (format, sample format, bitrate, tags, conversion); [`transcode`], [`Sound::save`], [`Encoder`] and
//!   [`Recorder`] write with it.
//! * [`Sound`] gains editing ([`Sound::edit`], [`mix`](Sound::mix), [`concat`](Sound::concat), [`reduce_noise`](Sound::reduce_noise)), loudness
//!   ([`Sound::loudness`], and a streaming [`LoudnessMeter`]) and waveform [`peaks`](Sound::peaks).
//! * [`RtpSender`], [`RtpReceiver`] and [`NetworkSink`] move audio over RTP (PCM or Opus) with an SDP description for the other end.
//!
//! ```no_run
//! use sturdy::audio::Sound;
//! use sturdy::media::{EditOp, EncodeOptions, Format};
//!
//! let sound = Sound::load("in.wav")?;
//! let quieter = sound.edit(EditOp::NormalizeLufs, -16.0, 0.0)?;
//! quieter.save("out.flac", &EncodeOptions { format: Format::Flac, ..EncodeOptions::default() })?;
//! # Ok::<(), sturdy::audio::AudioError>(())
//! ```

use cxx::UniquePtr;
use sturdy_sys::media::ffi;

pub use crate::audio::AudioError;
use crate::audio::{Audio, Capture, Sound, Stream};

/// An output file format.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Format {
    #[default]
    Wav = 0,
    Wave64 = 1,
    Aiff = 2,
    Flac = 3,
    OggVorbis = 4,
    Opus = 5,
    /// Needs libmp3lame at run time or an OS encoder.
    Mp3 = 6,
    /// Through the operating system's encoder only.
    Aac = 7,
    /// Apple Lossless in M4A.
    Alac = 8,
    RawPcm = 9,
}

/// How samples are stored in a PCM-style file.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum SampleFormat {
    U8 = 0,
    #[default]
    I16 = 1,
    I24 = 2,
    I32 = 3,
    F32 = 4,
    F64 = 5,
}

/// What an Opus encoder is tuned for.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum OpusApplication {
    #[default]
    Audio = 0,
    Voice = 1,
    LowDelay = 2,
}

/// Everything a writer needs; `Default` is 16-bit WAV with no conversion. Zero in a conversion field means "keep the source's".
#[derive(Debug, Clone, PartialEq)]
pub struct EncodeOptions {
    pub format: Format,
    pub sample_format: SampleFormat,
    pub dither: bool,
    pub variable_bitrate: bool,
    /// 0 picks the codec's default.
    pub bitrate_bps: u32,
    /// Codec quality 0..1, or a negative number for the codec's default.
    pub quality: f32,
    pub flac_compression: u32,
    pub opus_application: OpusApplication,
    pub opus_complexity: u32,
    pub opus_frame_ms: f32,
    /// Convert to this rate (0 keeps it).
    pub sample_rate: u32,
    /// Convert to this many channels (0 keeps them).
    pub channels: u32,
    pub gain: f32,
    /// Title, artist and so on.
    pub tags: Vec<(String, String)>,
}

impl Default for EncodeOptions {
    fn default() -> Self {
        let d = ffi::encode_options_default();
        Self {
            format: Format::Wav,
            sample_format: SampleFormat::I16,
            dither: d.dither,
            variable_bitrate: d.variable_bitrate,
            bitrate_bps: d.bitrate_bps,
            quality: d.quality,
            flac_compression: d.flac_compression,
            opus_application: OpusApplication::Audio,
            opus_complexity: d.opus_complexity,
            opus_frame_ms: d.opus_frame_ms,
            sample_rate: 0,
            channels: 0,
            gain: 1.0,
            tags: Vec::new(),
        }
    }
}

impl EncodeOptions {
    fn desc(&self) -> ffi::EncodeDesc {
        ffi::EncodeDesc {
            format: self.format as u32,
            sample_format: self.sample_format as u32,
            dither: self.dither,
            variable_bitrate: self.variable_bitrate,
            bitrate_bps: self.bitrate_bps,
            quality: self.quality,
            flac_compression: self.flac_compression,
            opus_application: self.opus_application as u32,
            opus_complexity: self.opus_complexity,
            opus_frame_ms: self.opus_frame_ms,
            sample_rate: self.sample_rate,
            channels: self.channels,
            gain: self.gain,
            tag_keys: self.tags.iter().map(|t| t.0.clone()).collect(),
            tag_values: self.tags.iter().map(|t| t.1.clone()).collect(),
        }
    }
}

fn path_str(path: &std::path::Path) -> String {
    path.to_string_lossy().into_owned()
}

/// What a file is (codec, channels, rate, length, layout, tags, markers, loop region) as JSON, without decoding it.
pub fn probe(path: impl AsRef<std::path::Path>) -> Result<String, AudioError> {
    Ok(ffi::probe_json(&path_str(path.as_ref()))?)
}

/// The formats this build writes and reads, as JSON.
pub fn formats() -> String {
    ffi::formats_json()
}

/// Reads `input`, converts it as `options` say and writes `output`.
pub fn transcode(input: impl AsRef<std::path::Path>, output: impl AsRef<std::path::Path>, options: &EncodeOptions) -> Result<(), AudioError> {
    Ok(ffi::transcode(&path_str(input.as_ref()), &path_str(output.as_ref()), &options.desc())?)
}

/// The numbered editing operations; `a` and `b` of [`Sound::edit`] mean what each variant says.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EditOp {
    /// Keep seconds `[a, b)`.
    Slice = 0,
    /// Cut seconds `[a, b)` out.
    Remove = 1,
    Reverse = 2,
    /// `a` decibels.
    GainDb = 3,
    /// Over `a` seconds.
    FadeIn = 4,
    /// Over `a` seconds.
    FadeOut = 5,
    /// To `a` dBFS.
    NormalizePeak = 6,
    /// To `a` LUFS (`b`: ceiling dBFS, 0 means -1).
    NormalizeLufs = 7,
    RemoveDc = 8,
    /// Below `a` dBFS (0 means -60), keeping `b` milliseconds (0 means 10).
    TrimSilence = 9,
    /// To `a` channels.
    ConvertChannels = 10,
    /// To `a` hertz.
    ConvertRate = 11,
    /// By factor `a` (pitch follows).
    ChangeSpeed = 12,
    /// To `a` times the length, keeping the pitch.
    TimeStretch = 13,
    /// By `a` semitones, keeping the length.
    PitchShift = 14,
    /// Balance `a` in -1..1.
    Pan = 15,
    /// `a` times.
    Repeat = 16,
    MidSideEncode = 17,
    MidSideDecode = 18,
    /// To `a` bits (with dither when `b` is non-zero).
    Quantize = 19,
}

/// BS.1770 loudness of a sound or a stream so far.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Loudness {
    /// Integrated, LUFS.
    pub integrated: f64,
    pub momentary_max: f64,
    pub short_term_max: f64,
    /// Loudness range, LU.
    pub range: f64,
    pub sample_peak_db: f64,
    pub true_peak_db: f64,
}

impl From<ffi::LoudnessDesc> for Loudness {
    fn from(d: ffi::LoudnessDesc) -> Self {
        Self {
            integrated: d.integrated,
            momentary_max: d.momentary_max,
            short_term_max: d.short_term_max,
            range: d.range,
            sample_peak_db: d.sample_peak_db,
            true_peak_db: d.true_peak_db,
        }
    }
}

/// One column of a waveform drawing.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Peak {
    pub min: f32,
    pub max: f32,
    pub rms: f32,
}

impl Sound {
    /// Encodes the sound to a file.
    pub fn save(&self, path: impl AsRef<std::path::Path>, options: &EncodeOptions) -> Result<(), AudioError> {
        Ok(ffi::save_sound(&self.0, &path_str(path.as_ref()), &options.desc())?)
    }

    /// Up to `frames` interleaved frames from `start_frame`.
    pub fn read(&self, start_frame: u64, frames: u64) -> Vec<f32> {
        ffi::sound_read(&self.0, start_frame, frames)
    }

    /// Applies one [`EditOp`], giving a new sound.
    pub fn edit(&self, op: EditOp, a: f64, b: f64) -> Result<Sound, AudioError> {
        Ok(Sound(ffi::sound_edit(&self.0, op as u32, a, b)?))
    }

    /// Mixes `other` in from `offset_seconds`, each at its own gain.
    pub fn mix(&self, other: &Sound, offset_seconds: f64, gain_self: f32, gain_other: f32) -> Result<Sound, AudioError> {
        Ok(Sound(ffi::sound_mix(&self.0, &other.0, offset_seconds, gain_self, gain_other)?))
    }

    /// Joins `other` after this sound, crossfading over `crossfade_seconds`.
    pub fn concat(&self, other: &Sound, crossfade_seconds: f64) -> Result<Sound, AudioError> {
        Ok(Sound(ffi::sound_concat(&self.0, &other.0, crossfade_seconds)?))
    }

    /// Spectral noise reduction. The noise profile is learned from `noise` (seconds, start to end), or estimated from the whole sound when the
    /// range is empty. `reduction_db` 0 means 12 dB.
    pub fn reduce_noise(&self, noise: Option<(f64, f64)>, reduction_db: f32) -> Result<Sound, AudioError> {
        let (start, end) = noise.unwrap_or((0.0, 0.0));
        Ok(Sound(ffi::sound_reduce_noise(&self.0, start, end, reduction_db)?))
    }

    pub fn loudness(&self) -> Loudness {
        ffi::sound_loudness(&self.0).into()
    }

    /// `columns` min/max/RMS columns over frames `[start_frame, end_frame)`, for one channel or the mix of all (`None`).
    pub fn peaks(&self, start_frame: u64, end_frame: u64, columns: u32, channel: Option<u32>) -> Result<Vec<Peak>, AudioError> {
        let columns_out = ffi::sound_peaks(&self.0, start_frame, end_frame, columns, channel.unwrap_or(u32::MAX))?;
        Ok(columns_out.into_iter().map(|p| Peak { min: p.min, max: p.max, rms: p.rms }).collect())
    }
}

/// Writes a file as you push frames, for audio too long or too live to hold in memory.
pub struct Encoder(UniquePtr<ffi::EncoderObj>);

unsafe impl Send for Encoder {}

impl Encoder {
    pub fn open(path: impl AsRef<std::path::Path>, channels: u32, sample_rate: u32, options: &EncodeOptions) -> Result<Self, AudioError> {
        Ok(Self(ffi::encoder_open(&path_str(path.as_ref()), channels, sample_rate, &options.desc())?))
    }

    /// Appends whole interleaved frames.
    pub fn write(&self, interleaved: &[f32]) -> Result<(), AudioError> {
        Ok(ffi::encoder_write(&self.0, interleaved)?)
    }

    /// Writes the trailer; the file is complete afterwards.
    pub fn finish(&self) -> Result<(), AudioError> {
        Ok(ffi::encoder_finish(&self.0)?)
    }
}

/// Records a microphone or a stream to a file on its own thread.
pub struct Recorder(UniquePtr<ffi::RecorderObj>);

unsafe impl Send for Recorder {}

impl Recorder {
    pub fn from_capture(capture: &Capture, path: impl AsRef<std::path::Path>, options: &EncodeOptions) -> Result<Self, AudioError> {
        Ok(Self(ffi::recorder_start_capture(&capture.0, &path_str(path.as_ref()), &options.desc())?))
    }

    pub fn from_stream(stream: &Stream, path: impl AsRef<std::path::Path>, options: &EncodeOptions) -> Result<Self, AudioError> {
        Ok(Self(ffi::recorder_start_stream(&stream.0, &path_str(path.as_ref()), &options.desc())?))
    }

    pub fn pause(&self, paused: bool) {
        ffi::recorder_pause(&self.0, paused);
    }

    /// Finishes the file; the recording's error if it failed.
    pub fn stop(&self) -> Result<(), AudioError> {
        Ok(ffi::recorder_stop(&self.0)?)
    }

    pub fn frames(&self) -> u64 {
        ffi::recorder_frames(&self.0)
    }

    pub fn seconds(&self) -> f64 {
        ffi::recorder_seconds(&self.0)
    }

    pub fn failed(&self) -> bool {
        ffi::recorder_failed(&self.0)
    }

    pub fn describe(&self) -> String {
        ffi::recorder_describe(&self.0)
    }
}

/// BS.1770 loudness metering of audio you feed in as it goes by.
pub struct LoudnessMeter(UniquePtr<ffi::MeterObj>);

unsafe impl Send for LoudnessMeter {}

impl LoudnessMeter {
    pub fn new(channels: u32, sample_rate: u32) -> Result<Self, AudioError> {
        Ok(Self(ffi::meter_new(channels, sample_rate)?))
    }

    /// Feeds whole interleaved frames.
    pub fn process(&self, interleaved: &[f32]) {
        ffi::meter_process(&self.0, interleaved);
    }

    /// Last 400 ms, LUFS.
    pub fn momentary(&self) -> f64 {
        ffi::meter_momentary(&self.0)
    }

    /// Last 3 s, LUFS.
    pub fn short_term(&self) -> f64 {
        ffi::meter_short_term(&self.0)
    }

    pub fn result(&self) -> Loudness {
        ffi::meter_result(&self.0).into()
    }

    pub fn reset(&self) {
        ffi::meter_reset(&self.0);
    }
}

/// How audio is carried in RTP.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RtpCodec {
    Pcm16 = 0,
    Pcm24 = 1,
    Opus = 2,
}

/// The audio an RTP stream carries and how it is packetised.
#[derive(Debug, Clone, PartialEq)]
pub struct RtpStream {
    pub codec: RtpCodec,
    pub sample_rate: u32,
    pub channels: u32,
    pub payload_type: u32,
    pub packet_ms: f32,
    pub opus_bitrate_bps: u32,
    pub opus_frame_ms: f32,
    pub opus_application: OpusApplication,
    pub name: String,
}

impl Default for RtpStream {
    fn default() -> Self {
        let d = ffi::rtp_stream_default();
        Self {
            codec: RtpCodec::Pcm24,
            sample_rate: d.sample_rate,
            channels: d.channels,
            payload_type: d.payload_type,
            packet_ms: d.packet_ms,
            opus_bitrate_bps: d.opus_bitrate_bps,
            opus_frame_ms: d.opus_frame_ms,
            opus_application: OpusApplication::Audio,
            name: String::new(),
        }
    }
}

impl RtpStream {
    fn desc(&self) -> ffi::RtpStreamDesc {
        ffi::RtpStreamDesc {
            codec: self.codec as u32,
            sample_rate: self.sample_rate,
            channels: self.channels,
            payload_type: self.payload_type,
            packet_ms: self.packet_ms,
            opus_bitrate_bps: self.opus_bitrate_bps,
            opus_frame_ms: self.opus_frame_ms,
            opus_application: self.opus_application as u32,
            name: self.name.clone(),
        }
    }
}

/// Counters of an RTP sender or receiver (fields that do not apply to one side stay zero).
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct RtpStats {
    pub packets: u64,
    pub bytes: u64,
    pub packets_lost: u64,
    pub packets_late: u64,
    pub packets_duplicate: u64,
    pub packets_reordered: u64,
    pub packets_invalid: u64,
    pub concealed_frames: u64,
    pub jitter_ms: f64,
    pub round_trip_ms: f64,
    pub fraction_lost: f32,
    pub reports: u64,
}

impl From<ffi::RtpStatsDesc> for RtpStats {
    fn from(d: ffi::RtpStatsDesc) -> Self {
        Self {
            packets: d.packets,
            bytes: d.bytes,
            packets_lost: d.packets_lost,
            packets_late: d.packets_late,
            packets_duplicate: d.packets_duplicate,
            packets_reordered: d.packets_reordered,
            packets_invalid: d.packets_invalid,
            concealed_frames: d.concealed_frames,
            jitter_ms: d.jitter_ms,
            round_trip_ms: d.round_trip_ms,
            fraction_lost: d.fraction_lost,
            reports: d.reports,
        }
    }
}

/// Sends audio you write to one destination as RTP.
pub struct RtpSender(UniquePtr<ffi::SenderObj>);

unsafe impl Send for RtpSender {}

impl RtpSender {
    /// `local_port` 0 picks one; `paced` spreads packets over time instead of sending them as written.
    pub fn new(host: &str, port: u16, stream: &RtpStream, local_port: u16, paced: bool) -> Result<Self, AudioError> {
        Ok(Self(ffi::sender_new(host, port, &stream.desc(), local_port, paced)?))
    }

    /// Writes whole interleaved frames; `false` if the socket or encoder failed.
    pub fn write(&self, interleaved: &[f32]) -> bool {
        ffi::sender_write(&self.0, interleaved)
    }

    pub fn flush(&self) {
        ffi::sender_flush(&self.0);
    }

    pub fn stats(&self) -> RtpStats {
        ffi::sender_stats(&self.0).into()
    }

    /// The SDP the receiving end needs.
    pub fn sdp(&self) -> String {
        ffi::sender_sdp(&self.0)
    }

    pub fn describe(&self) -> String {
        ffi::sender_describe(&self.0)
    }
}

/// Receives an RTP stream into an audio [`Stream`] with a jitter buffer, loss concealment and rate conversion.
pub struct RtpReceiver(UniquePtr<ffi::ReceiverObj>);

unsafe impl Send for RtpReceiver {}

impl RtpReceiver {
    /// `bind_address` and `multicast_group` may be empty; `port` 0 picks a free one ([`port`](Self::port)). `jitter_ms` 0 and a negative
    /// `cushion_ms` take the defaults.
    pub fn new(bind_address: &str, port: u16, multicast_group: &str, stream: &RtpStream, engine_rate: u32, jitter_ms: f32, cushion_ms: f32) -> Result<Self, AudioError> {
        Ok(Self(ffi::receiver_new(bind_address, port, multicast_group, &stream.desc(), engine_rate, jitter_ms, cushion_ms)?))
    }

    pub fn port(&self) -> u16 {
        ffi::receiver_port(&self.0)
    }

    pub fn stats(&self) -> RtpStats {
        ffi::receiver_stats(&self.0).into()
    }

    /// The received audio, to play with [`Audio::play`](crate::audio::Audio::play) or record.
    pub fn stream(&self) -> Stream {
        Stream(ffi::receiver_stream(&self.0))
    }

    pub fn describe(&self) -> String {
        ffi::receiver_describe(&self.0)
    }
}

/// Sends what one output of an [`Audio`] system plays to a network destination, as RTP.
pub struct NetworkSink(UniquePtr<ffi::NetworkSinkObj>);

unsafe impl Send for NetworkSink {}

impl NetworkSink {
    pub fn start(audio: &Audio, output: u32, host: &str, port: u16, stream: &RtpStream) -> Result<Self, AudioError> {
        Ok(Self(ffi::network_sink_start(audio.system(), output, host, port, &stream.desc())?))
    }

    pub fn sdp(&self) -> String {
        ffi::network_sink_sdp(&self.0)
    }

    pub fn describe(&self) -> String {
        ffi::network_sink_describe(&self.0)
    }
}
