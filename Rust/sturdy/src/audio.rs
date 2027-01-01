//! Audio: an engine with a device behind it, streams you push audio into, buses, and voices. Independent of [`Engine`](crate::Engine).
//!
//! A stream is a stream. A voice call, a music service and a decoder all do the same thing: create a [`Stream`] at the rate and channel
//! count of the audio you have, [`push`](Stream::push) it as it arrives, and [`play`](Audio::play) it. The engine resamples to its own
//! rate, steers out clock drift, rides through underruns with silence and re-buffers, and mixes the channels onto whatever the output
//! is (mono, stereo, 5.1, 7.1) by their roles. Put each participant on its own [`Bus`] for a volume, a mute and a meter, or place a
//! stream in the world with [`PlayOptions::spatial`] for directional audio.
//!
//! ```no_run
//! use sturdy::audio::{Audio, ChannelLayout, OutputLayout, PlayOptions, StreamOptions};
//!
//! let audio = Audio::new(OutputLayout::Stereo)?;
//! let call = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 48_000, prefill_seconds: 0.04, ..Default::default() })?;
//! let bus = audio.create_bus("alice", None, 1.0).expect("a bus");
//! let voice = audio.play(&call, &PlayOptions { bus: Some(bus), ..Default::default() }).expect("a voice");
//! // From the network thread, as decoded frames arrive (interleaved):
//! let accepted = call.push_i16(&[0i16; 960 * 2]);
//! # let _ = (accepted, voice);
//! # Ok::<(), sturdy::audio::AudioError>(())
//! ```

use cxx::UniquePtr;
use glam::{Quat, Vec3};
use sturdy_sys::audio::ffi;

/// The traits to implement for your own nodes, and the blocks of audio they work on.
pub use sturdy_sys::audio::{Block, EffectNode, KeyBlock, SourceNode};
use sturdy_sys::audio::{EffectNodeBox, ParameterCallbackBox, SourceNodeBox};

/// What went wrong creating an audio system or a stream.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AudioError(pub String);

impl std::fmt::Display for AudioError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for AudioError {}

impl From<cxx::Exception> for AudioError {
    fn from(e: cxx::Exception) -> Self {
        Self(e.what().to_string())
    }
}

/// The speakers of the output.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum OutputLayout {
    #[default]
    Stereo,
    Mono,
    Quad,
    Surround5_1,
    Surround7_1,
}

impl OutputLayout {
    fn code(self) -> u32 {
        match self {
            Self::Stereo => 0,
            Self::Mono => 1,
            Self::Quad => 2,
            Self::Surround5_1 => 3,
            Self::Surround7_1 => 4,
        }
    }
}

/// The engine's own format.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AudioConfig {
    /// 8 000 to [`MAX_SAMPLE_RATE`] (values outside are clamped). Mixing is 32-bit float at this rate.
    pub sample_rate: u32,
    /// Frames per mix block; 0 chooses about 5 ms for the rate (256 at 48 kHz, 2048 at 384 kHz).
    pub block_frames: u32,
}

impl Default for AudioConfig {
    fn default() -> Self {
        Self { sample_rate: 48_000, block_frames: 0 }
    }
}

/// The highest sample rate the engine mixes at and a stream may carry.
pub const MAX_SAMPLE_RATE: u32 = 384_000;

/// One output of the system: its speakers and the device it plays on.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Output {
    pub layout: OutputLayout,
    /// A name from [`playback_devices`]; `None` is the default device for output 0 and nothing for the others.
    pub device: Option<String>,
}

/// What the channels of a stream are.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ChannelLayout {
    /// The conventional layout for the channel count (1 mono, 2 stereo, 4 quad, 6 5.1, 8 7.1; anything else discrete).
    #[default]
    Auto,
    /// Independent signals: channel `i` goes to speaker `i`, nothing is folded.
    Discrete,
    Mono,
    Stereo,
    Quad,
    Surround5_1,
    Surround7_1,
}

impl ChannelLayout {
    fn code(self) -> u32 {
        match self {
            Self::Auto => 0,
            Self::Discrete => 1,
            Self::Mono => 2,
            Self::Stereo => 3,
            Self::Quad => 4,
            Self::Surround5_1 => 5,
            Self::Surround7_1 => 6,
        }
    }
}

/// How a stream buffers.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct StreamOptions {
    /// 1..=256.
    pub channels: u32,
    /// The rate of the frames you push.
    pub sample_rate: u32,
    pub layout: ChannelLayout,
    /// Capacity between your thread and the mixer.
    pub buffer_seconds: f32,
    /// Audio collected before playing starts, and the level the drift control steers to; after an underrun the stream waits for this much
    /// again. 0 starts at once. About 0.04 suits network audio.
    pub prefill_seconds: f32,
    /// If the backlog exceeds this, the oldest audio is dropped to get back to the prefill, so a stalled consumer never becomes seconds
    /// of latency. 0 never drops.
    pub max_latency_seconds: f32,
    /// Nudge the playback rate by up to 0.2% to absorb the difference between your clock and the output's.
    pub adaptive_rate: bool,
}

impl Default for StreamOptions {
    fn default() -> Self {
        Self { channels: 2, sample_rate: 48_000, layout: ChannelLayout::Auto, buffer_seconds: 2.0, prefill_seconds: 0.0, max_latency_seconds: 0.0, adaptive_rate: true }
    }
}

/// Health of a stream.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct StreamStats {
    pub buffered_seconds: f64,
    /// Times the mixer found too little data and played silence.
    pub underruns: u64,
    /// Frames discarded to stay under `max_latency_seconds`.
    pub dropped_frames: u64,
    /// Frames `push` could not store because the ring was full.
    pub overflowed_frames: u64,
    /// Current clock-drift correction (a fraction; 0.001 plays 0.1% faster).
    pub rate_adjustment: f64,
}

/// What the system is running on.
#[derive(Debug, Clone, PartialEq)]
pub struct AudioInfo {
    /// "PulseAudio", "PipeWire", "ALSA", "WASAPI", ...; empty for a headless system.
    pub backend: String,
    /// No audio system could be opened: the engine runs, but nothing is audible. Worth telling the person.
    pub silent: bool,
    pub sample_rate: u32,
    pub block_frames: u32,
    /// Seconds between a sample being mixed and leaving the speakers.
    pub output_latency_seconds: f64,
    pub output_channels: u32,
}

/// A mix bus: voices on it share its volume, mute and meter.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct Bus(u32);

impl Bus {
    /// The engine's number for the bus (for the other audio modules of this crate).
    pub(crate) fn id(self) -> u32 {
        self.0
    }
}

/// A playing sound. It keeps playing if dropped; call [`Audio::stop`] to end it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct Voice(pub(crate) u64);

/// How a stream is played.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PlayOptions {
    /// `None` plays on the output's master bus.
    pub bus: Option<Bus>,
    pub volume: f32,
    pub pitch: f32,
    /// Placed in the world at `position` and panned from there; otherwise heard as it arrived (stereo stays stereo).
    pub spatial: bool,
    pub position: Vec3,
    /// Start over at the end (only for [`Sound`]s: streams and generators play as long as they are fed).
    pub looping: bool,
}

impl Default for PlayOptions {
    fn default() -> Self {
        Self { bus: None, volume: 1.0, pitch: 1.0, spatial: false, position: Vec3::ZERO, looping: false }
    }
}

/// Audio you push; played by a voice. Cheap to push from any one thread while the mixer reads it.
pub struct Stream(pub(crate) UniquePtr<ffi::StreamBox>);

// The ring is single producer, single consumer: one thread pushes (`&self` methods take no lock) while the mixer reads. Moving the
// handle between threads is fine; sharing `&Stream` across several pushing threads is not, so `Sync` is deliberately not implemented.
unsafe impl Send for Stream {}

impl Stream {
    /// Appends interleaved frames; returns how many *frames* were stored (fewer than given if the ring is full).
    pub fn push(&self, interleaved: &[f32]) -> usize {
        ffi::stream_push(&self.0, interleaved)
    }

    /// [`push`](Self::push) for 16-bit PCM, converted to float on the way in.
    pub fn push_i16(&self, interleaved: &[i16]) -> usize {
        ffi::stream_push_i16(&self.0, interleaved)
    }

    /// Marks the end: the voice finishes once it has drained.
    pub fn close(&self) {
        ffi::stream_close(&self.0);
    }

    pub fn channels(&self) -> u32 {
        ffi::stream_channels(&self.0)
    }

    /// Everything about the stream as JSON: format, layout, rates, backlog, underruns, dropped and overflowed frames, drift correction.
    pub fn describe(&self) -> String {
        ffi::stream_describe(&self.0)
    }

    pub fn stats(&self) -> StreamStats {
        let s = ffi::stream_stats(&self.0);
        StreamStats {
            buffered_seconds: s.buffered_seconds,
            underruns: s.underruns,
            dropped_frames: s.dropped_frames,
            overflowed_frames: s.overflowed_frames,
            rate_adjustment: s.rate_adjustment,
        }
    }
}

/// An audio device on this machine.
#[derive(Debug, Clone, PartialEq)]
pub struct Device {
    /// What to pass to [`Audio::with_device`] or [`Capture::start`].
    pub name: String,
    pub is_default: bool,
    /// Highest channel count it reports (0 when unknown).
    pub max_channels: u32,
    /// Native sample rates it lists (empty when it only says "anything").
    pub sample_rates: Vec<u32>,
}

fn devices(list: Vec<ffi::DeviceDesc>) -> Vec<Device> {
    list.into_iter().map(|d| Device { name: d.name, is_default: d.is_default, max_channels: d.max_channels, sample_rates: d.sample_rates }).collect()
}

/// Output devices (speakers, headsets) on this machine.
pub fn playback_devices() -> Vec<Device> {
    devices(ffi::playback_devices())
}

/// Input devices (microphones, line inputs) on this machine.
pub fn capture_devices() -> Vec<Device> {
    devices(ffi::capture_devices())
}

/// Every catalog effect as JSON, with each parameter's unit, range, default and choices: the data for an effect picker.
pub fn effect_catalog() -> String {
    ffi::effect_catalog()
}

/// The names of the effects [`Audio::add_bus_effect`] knows.
pub fn effect_kinds() -> Vec<String> {
    ffi::effect_kinds()
}

/// A microphone or audio interface. Read what it captured with [`read`](Self::read) (to encode and send it), meter it with
/// [`peak`](Self::peak), or play it through the engine with [`Audio::play_capture`].
pub struct Capture(pub(crate) UniquePtr<ffi::CaptureBox>);

// One thread reads (`read` takes `&mut self`); the device thread fills the ring on its own.
unsafe impl Send for Capture {}

impl Capture {
    /// Opens `device` (a name from [`capture_devices`]; `None` is the default input). `sample_rate` 0 takes the device's own rate;
    /// `channels` 0 takes everything it offers (use 1 or 2 for a voice microphone).
    pub fn start(device: Option<&str>, sample_rate: u32, channels: u32) -> Result<Self, AudioError> {
        Ok(Self(ffi::capture_start(device.unwrap_or(""), sample_rate, channels, 1.0)?))
    }

    pub fn channels(&self) -> u32 {
        ffi::capture_channels(&self.0)
    }

    pub fn sample_rate(&self) -> u32 {
        ffi::capture_sample_rate(&self.0)
    }

    pub fn device_name(&self) -> String {
        ffi::capture_device_name(&self.0)
    }

    /// Fills `out` with interleaved frames captured since the last read (`out.len() / channels` at most); returns how many frames.
    pub fn read(&mut self, out: &mut [f32]) -> usize {
        ffi::capture_read(&self.0, out)
    }

    /// [`read`](Self::read) as 16-bit PCM.
    pub fn read_i16(&mut self, out: &mut [i16]) -> usize {
        let mut floats = vec![0.0f32; out.len()];
        let frames = ffi::capture_read(&self.0, &mut floats);
        let channels = self.channels().max(1) as usize;
        for (o, f) in out.iter_mut().zip(&floats).take(frames * channels) {
            *o = (f.clamp(-1.0, 1.0) * 32767.0).round() as i16;
        }
        frames
    }

    /// Highest absolute sample of a channel since the last call, for level meters.
    pub fn peak(&self, channel: u32) -> f32 {
        ffi::capture_peak(&self.0, channel)
    }

    /// Everything about the microphone as JSON: device, channels, rate, layout, dropped samples, and the source it feeds.
    pub fn describe(&self) -> String {
        ffi::capture_describe(&self.0)
    }

    /// Samples the device had to drop because nothing was reading fast enough.
    pub fn dropped_samples(&self) -> u64 {
        ffi::capture_dropped_samples(&self.0)
    }
}

/// The audio system: an engine, and (unless headless) the device that plays it.
pub struct Audio(UniquePtr<ffi::SystemBox>);

// Every operation goes through the engine's lock-free command queue, which is built for any thread to call.
unsafe impl Send for Audio {}
unsafe impl Sync for Audio {}

impl Audio {
    /// The engine behind it (for the other audio modules of this crate).
    pub(crate) fn system(&self) -> &ffi::SystemBox {
        &self.0
    }

    /// Starts an engine at 48 kHz on the default output device. A machine with no audio system still gets an engine (see
    /// [`AudioInfo::silent`]) rather than an error.
    pub fn new(layout: OutputLayout) -> Result<Self, AudioError> {
        Self::with_outputs(&[Output { layout, device: None }])
    }

    /// [`new`](Self::new) on a named output device (one of [`playback_devices`]).
    pub fn with_device(layout: OutputLayout, device: &str) -> Result<Self, AudioError> {
        Self::with_outputs(&[Output { layout, device: Some(device.to_string()) }])
    }

    /// Several outputs, each on its own device: output 0 is the primary (the default device unless named) and drives the clock; the
    /// others play on the device they name, or nowhere. Put a bus on an output with [`master_bus_of`](Self::master_bus_of) and
    /// [`create_bus_on`](Self::create_bus_on), and everything played on it is heard there: a headset for the call, speakers for the
    /// music, a virtual cable for a recording.
    pub fn with_outputs(outputs: &[Output]) -> Result<Self, AudioError> {
        Self::with_config(&AudioConfig::default(), outputs)
    }

    /// [`with_outputs`](Self::with_outputs) with the engine's own rate and block size. Run it at 384 000 Hz for ultra-high-fidelity
    /// streams: a stream at the engine's rate passes through sample for sample.
    pub fn with_config(config: &AudioConfig, outputs: &[Output]) -> Result<Self, AudioError> {
        let layouts: Vec<u32> = outputs.iter().map(|o| o.layout.code()).collect();
        let devices: Vec<String> = outputs.iter().map(|o| o.device.clone().unwrap_or_default()).collect();
        Ok(Self(ffi::system_new(&layouts, &devices, config.sample_rate, config.block_frames, false)?))
    }

    /// An engine with no device: you mix it yourself with [`pull`](Self::pull) (an offline render, a test, your own output).
    pub fn headless(layout: OutputLayout, sample_rate: u32, block_frames: u32) -> Result<Self, AudioError> {
        Self::headless_outputs(&[layout], sample_rate, block_frames)
    }

    /// The sample rate the engine settled on.
    pub fn sample_rate(&self) -> u32 {
        self.info().sample_rate
    }

    /// [`headless`](Self::headless) with several outputs, each mixed with [`pull_output`](Self::pull_output).
    pub fn headless_outputs(layouts: &[OutputLayout], sample_rate: u32, block_frames: u32) -> Result<Self, AudioError> {
        let codes: Vec<u32> = layouts.iter().map(|l| l.code()).collect();
        Ok(Self(ffi::system_new(&codes, &Vec::new(), sample_rate, block_frames, true)?))
    }

    pub fn output_count(&self) -> u32 {
        ffi::system_output_count(&self.0)
    }

    /// Appends an effect from the catalog ([`effect_kinds`]: "compressor", "equalizer", "limiter", "noise_reduction", ...) to a bus, with
    /// named parameters. `false` if the kind or a parameter name is unknown.
    pub fn add_bus_effect(&self, bus: Bus, kind: &str, params: &[(&str, f32)]) -> bool {
        let params: Vec<ffi::EffectParamDesc> = params.iter().map(|&(name, value)| ffi::EffectParamDesc { name: name.to_string(), value }).collect();
        ffi::bus_add_effect(&self.0, bus.0, kind, &params)
    }

    /// Plays a microphone through the engine (monitoring, or a bus with effects); `None` if no voice could start.
    pub fn play_capture(&self, capture: &Capture, options: &PlayOptions) -> Option<Voice> {
        let desc = ffi::PlayDesc {
            bus: options.bus.map_or(u32::MAX, |b| b.0),
            volume: options.volume,
            pitch: options.pitch,
            spatial: options.spatial,
            position: options.position.to_array(),
        };
        match ffi::play_capture(&self.0, &capture.0, &desc) {
            0 => None,
            id => Some(Voice(id)),
        }
    }

    pub fn info(&self) -> AudioInfo {
        let i = ffi::system_info(&self.0);
        AudioInfo {
            backend: i.backend,
            silent: i.silent,
            sample_rate: i.sample_rate,
            block_frames: i.block_frames,
            output_latency_seconds: i.output_latency_seconds,
            output_channels: i.output_channels,
        }
    }

    /// Headless only: mixes `frames` frames into `out` (`frames * output_channels` floats, interleaved). Does nothing for a system with a device,
    /// or if `out` is too short.
    pub fn pull(&self, out: &mut [f32], frames: u32) {
        ffi::system_pull(&self.0, 0, out, frames);
    }

    /// [`pull`](Self::pull) for output `output`.
    pub fn pull_output(&self, output: u32, out: &mut [f32], frames: u32) {
        ffi::system_pull(&self.0, output, out, frames);
    }

    /// A stream for audio you will push.
    pub fn create_stream(&self, options: &StreamOptions) -> Result<Stream, AudioError> {
        Ok(Stream(ffi::stream_new(
            &self.0,
            options.channels,
            options.sample_rate,
            options.buffer_seconds,
            options.prefill_seconds,
            options.max_latency_seconds,
            options.adaptive_rate,
            options.layout.code(),
        )?))
    }

    /// Plays a stream; `None` if the engine could not start another voice.
    pub fn play(&self, stream: &Stream, options: &PlayOptions) -> Option<Voice> {
        let desc = ffi::PlayDesc {
            bus: options.bus.map_or(u32::MAX, |b| b.0),
            volume: options.volume,
            pitch: options.pitch,
            spatial: options.spatial,
            position: options.position.to_array(),
        };
        match ffi::play_stream(&self.0, &stream.0, &desc) {
            0 => None,
            id => Some(Voice(id)),
        }
    }

    // ---- buses ----------------------------------------------------------------------------------

    /// The output's master bus.
    pub fn master_bus(&self) -> Bus {
        Bus(ffi::bus_master(&self.0, 0))
    }

    /// The master bus of output `output`; `None` if there is no such output.
    pub fn master_bus_of(&self, output: u32) -> Option<Bus> {
        match ffi::bus_master(&self.0, output) {
            u32::MAX => None,
            id => Some(Bus(id)),
        }
    }

    /// A bus under `parent` (the master when `None`) on the primary output; `None` if the engine has no room for another.
    pub fn create_bus(&self, name: &str, parent: Option<Bus>, volume: f32) -> Option<Bus> {
        self.create_bus_on(0, name, parent, volume)
    }

    /// [`create_bus`](Self::create_bus) on output `output`. `parent` must be a bus of that output.
    pub fn create_bus_on(&self, output: u32, name: &str, parent: Option<Bus>, volume: f32) -> Option<Bus> {
        match ffi::bus_create(&self.0, output, name, parent.map_or(u32::MAX, |b| b.0), volume) {
            u32::MAX => None,
            id => Some(Bus(id)),
        }
    }

    pub fn set_bus_volume(&self, bus: Bus, volume: f32) {
        ffi::bus_set_volume(&self.0, bus.0, volume);
    }

    pub fn set_bus_muted(&self, bus: Bus, muted: bool) {
        ffi::bus_set_muted(&self.0, bus.0, muted);
    }

    /// `(peak, rms)` of the last mixed block of a bus, for level meters.
    pub fn bus_levels(&self, bus: Bus) -> (f32, f32) {
        let [peak, rms] = ffi::bus_levels(&self.0, bus.0);
        (peak, rms)
    }

    // ---- introspection --------------------------------------------------------------------------
    //
    // Everything the engine knows about its parts, as JSON documents with stable snake_case field names (parse them with serde_json or
    // anything else). Values the mixer changes by itself are the last ones it published, at most one block old.

    /// The engine: format, limits, live counters, every output and every bus with its effect chain, parameters and meters.
    pub fn describe(&self) -> String {
        ffi::system_describe(&self.0)
    }

    /// One output: its speakers by role, kind, device and levels. `None` for an unknown output.
    pub fn describe_output(&self, output: u32) -> Option<String> {
        Some(ffi::output_describe(&self.0, output)).filter(|s| !s.is_empty())
    }

    /// One bus: volume, mute, levels, children, and its effect chain (every parameter's range and current value, latency, meters).
    pub fn describe_bus(&self, bus: Bus) -> Option<String> {
        Some(ffi::bus_describe(&self.0, bus.0)).filter(|s| !s.is_empty())
    }

    /// One voice: state, placement and distance model, what the mixer is doing with it (gain, distance, direction, occlusion), its
    /// source, and its effects. `None` once the voice has finished.
    pub fn describe_voice(&self, voice: Voice) -> Option<String> {
        Some(ffi::voice_describe(&self.0, voice.0)).filter(|s| !s.is_empty())
    }

    /// The voices that can be described.
    pub fn voices(&self) -> Vec<Voice> {
        ffi::voice_ids(&self.0).into_iter().map(Voice).collect()
    }

    /// Every bus, masters first.
    pub fn buses(&self) -> Vec<Bus> {
        ffi::bus_ids(&self.0).into_iter().map(Bus).collect()
    }

    // ---- voices ---------------------------------------------------------------------------------

    /// Ends a voice, fading out over `fade_seconds`.
    pub fn stop(&self, voice: Voice, fade_seconds: f32) {
        ffi::voice_stop(&self.0, voice.0, fade_seconds);
    }

    pub fn set_volume(&self, voice: Voice, volume: f32) {
        ffi::voice_set_volume(&self.0, voice.0, volume);
    }

    pub fn set_pitch(&self, voice: Voice, pitch: f32) {
        ffi::voice_set_pitch(&self.0, voice.0, pitch);
    }

    pub fn set_paused(&self, voice: Voice, paused: bool) {
        ffi::voice_set_paused(&self.0, voice.0, paused);
    }

    /// Moves a spatial voice; `velocity` feeds Doppler.
    pub fn set_position(&self, voice: Voice, position: Vec3, velocity: Vec3) {
        ffi::voice_set_position(&self.0, voice.0, position.to_array(), velocity.to_array());
    }

    /// Where the listener is and which way they face (the engine's right-handed world: -Z is forward).
    /// One frame of the audio world (the same one the engine and the C ABI run): sets the listener, hands the spatial voices to the acoustics
    /// provider ([`enable_acoustics`](Self::enable_acoustics)), advances the physical reverbs, collects finished voices and runs callbacks. Call it
    /// every frame with the time since the last call; the listener's velocity (for Doppler) comes from its movement between calls.
    pub fn update(&self, delta_seconds: f32, position: Vec3, rotation: Quat) {
        ffi::system_update(&self.0, delta_seconds, position.to_array(), rotation.to_array());
    }

    pub fn set_listener(&self, position: Vec3, rotation: Quat, velocity: Vec3) {
        ffi::set_listener(&self.0, position.to_array(), rotation.to_array(), velocity.to_array());
    }
}

// ---- nodes: effects and sources of your own, routing graphs, game parameters --------------------------------------------------------------
//
// ```no_run
// use sturdy::audio::{Audio, Block, Effect, EffectNode, OutputLayout, ParameterDef};
//
// struct Tremolo { rate: f32, depth: f32, phase: f32, sample_rate: f32 }
// impl EffectNode for Tremolo {
//     fn prepare(&mut self, sample_rate: f32, _channels: u32, _max_frames: u32) { self.sample_rate = sample_rate; }
//     fn process(&mut self, block: &mut Block<'_>) {
//         let start = self.phase;
//         for channel in block.channels_mut() {
//             let mut phase = start;
//             for sample in channel {
//                 *sample *= 1.0 - self.depth * (0.5 + 0.5 * (phase * std::f32::consts::TAU).sin());
//                 phase = (phase + self.rate / self.sample_rate).fract();
//             }
//             self.phase = phase;
//         }
//     }
//     fn set_parameter(&mut self, index: usize, value: f32) { if index == 0 { self.rate = value } else { self.depth = value } }
// }
//
// let audio = Audio::new(OutputLayout::Stereo)?;
// let effect = Effect::custom("Tremolo", &[ParameterDef::new("rate", 0.1, 20.0, 5.0), ParameterDef::new("depth", 0.0, 1.0, 0.5)],
//                             Tremolo { rate: 5.0, depth: 0.5, phase: 0.0, sample_rate: 48_000.0 });
// let bus = audio.create_bus("guitar", None, 1.0).unwrap();
// audio.add_effect(bus, effect);
// # Ok::<(), sturdy::audio::AudioError>(())
// ```

/// A parameter of an effect you wrote: shown in introspection, clamped to its range, settable by name, mappable from game values.
#[derive(Debug, Clone, PartialEq)]
pub struct ParameterDef {
    pub name: String,
    pub unit: String,
    pub minimum: f32,
    pub maximum: f32,
    pub default_value: f32,
    /// Sweeps are better shown logarithmically (frequencies).
    pub logarithmic: bool,
}

impl ParameterDef {
    pub fn new(name: &str, minimum: f32, maximum: f32, default_value: f32) -> Self {
        Self { name: name.to_string(), unit: String::new(), minimum, maximum, default_value, logarithmic: false }
    }

    pub fn with_unit(mut self, unit: &str) -> Self {
        self.unit = unit.to_string();
        self
    }

    pub fn logarithmic(mut self) -> Self {
        self.logarithmic = true;
        self
    }
}

/// An effect that is not placed yet: a catalog effect, one of yours, or a [`Graph`] used as one. Put it on a bus with
/// [`Audio::add_effect`] or in a graph with [`Graph::add_effect`]; either takes it.
pub struct Effect(UniquePtr<ffi::EffectObj>);

unsafe impl Send for Effect {}

impl Effect {
    /// A catalog effect by token (see [`effect_kinds`]) with named parameters.
    pub fn catalog(kind: &str, params: &[(&str, f32)]) -> Result<Self, AudioError> {
        let params: Vec<ffi::EffectParamDesc> = params.iter().map(|&(name, value)| ffi::EffectParamDesc { name: name.to_string(), value }).collect();
        Ok(Self(ffi::effect_new_catalog(kind, &params)?))
    }

    /// Your own effect. The parameters you list are what the engine clamps, shows and maps; `set_parameter` on the node receives the values.
    pub fn custom(name: &str, parameters: &[ParameterDef], node: impl EffectNode) -> Self {
        Self::build(name, parameters, node, false)
    }

    /// Your own effect that can listen to a sidechain key (`process_keyed` is called while one is connected).
    pub fn custom_with_sidechain(name: &str, parameters: &[ParameterDef], node: impl EffectNode) -> Self {
        Self::build(name, parameters, node, true)
    }

    fn build(name: &str, parameters: &[ParameterDef], node: impl EffectNode, sidechain: bool) -> Self {
        let defs: Vec<ffi::ParameterDefDesc> = parameters
            .iter()
            .map(|p| ffi::ParameterDefDesc {
                name: p.name.clone(),
                unit: p.unit.clone(),
                minimum: p.minimum,
                maximum: p.maximum,
                default_value: p.default_value,
                logarithmic: p.logarithmic,
            })
            .collect();
        Self(ffi::effect_new_custom(name, &defs, Box::new(EffectNodeBox(Box::new(node))), sidechain))
    }
}

/// A generator that is not playing yet: one of yours, or a [`Graph`] used as one.
pub struct Source(UniquePtr<ffi::SourceObj>);

unsafe impl Send for Source {}

impl Source {
    /// Your own generator: `channels` channels at `sample_rate` (up to 384 kHz; the engine converts). A `live` source that comes up short is
    /// only starved (silence, asked again) rather than finished.
    pub fn custom(channels: u32, sample_rate: u32, live: bool, node: impl SourceNode) -> Result<Self, AudioError> {
        Ok(Self(ffi::source_new_custom(channels, sample_rate, live, Box::new(SourceNodeBox(Box::new(node))))?))
    }

    /// A synthesis patch described as JSON, at the engine's rate: oscillators, noise (white, pink, brown), LFOs, random modulators, envelopes
    /// (ADSR, AR, multi-segment), filters, waveshapers (clip, fold, tanh, sine, Chebyshev, asymmetric, bit crush, rectify), resonator banks,
    /// waveguides (string, tube), modal synthesis, delays, arithmetic and more, wired by naming nodes. Its `param` nodes are its controls
    /// ([`set_parameter`](Self::set_parameter)). A mistake comes back as an error naming the node. The node types are listed in
    /// `Audio/src/Audio/AudioData.hpp`.
    ///
    /// ```no_run
    /// # use sturdy::audio::{Audio, OutputLayout, Source, PlayOptions};
    /// # let audio = Audio::new(OutputLayout::Stereo)?;
    /// let wind = Source::patch(&audio, r#"{ "nodes": [
    ///     {"id": "gust", "type": "param", "name": "gust", "default": 0.5, "min": 0, "max": 1},
    ///     {"id": "air", "type": "noise", "color": "brown"},
    ///     {"id": "cut", "type": "scale", "input": "gust", "scale": 1500, "offset": 200},
    ///     {"id": "out", "type": "filter", "band": "band", "input": "air", "cutoff": "cut", "q": 1.2} ], "output": "out" }"#)?;
    /// audio.play_source(&wind, &PlayOptions::default());
    /// wind.set_parameter("gust", 0.9);
    /// # Ok::<(), sturdy::audio::AudioError>(())
    /// ```
    pub fn patch(audio: &Audio, json: &str) -> Result<Self, AudioError> {
        Ok(Self(ffi::source_new_patch(&audio.0, json)?))
    }

    /// [`patch`](Self::patch) with sounds a `granular` node can name: `{"type": "granular", "sound": "rain", ...}` reads the sound given as `"rain"`.
    pub fn patch_with_sounds(audio: &Audio, json: &str, sounds: &[(&str, &Sound)]) -> Result<Self, AudioError> {
        let resolver = ffi::resolver_new();
        for &(name, sound) in sounds {
            ffi::resolver_add(&resolver, name, &sound.0);
        }
        Ok(Self(ffi::source_new_patch_resolved(&audio.0, json, &resolver)?))
    }

    /// A control of a patch (a `param` node) or of a graph played as a source (`node.parameter`); safe while it plays. `false` if there is no
    /// such control (or this kind of source has none).
    pub fn set_parameter(&self, name: &str, value: f32) -> bool {
        ffi::source_set_parameter(&self.0, name, value)
    }

    /// Format, layout, timeline and kind-specific details (a patch lists its controls and their values) as JSON.
    pub fn describe(&self) -> String {
        ffi::source_describe(&self.0)
    }
}

/// A decoded sound: loaded from a file (WAV, FLAC, MP3, Ogg, Opus, AIFF, ...) or built from samples. It is shared with the voices playing it, so
/// it can be played any number of times, and is the material a granular patch node cuts into grains.
pub struct Sound(pub(crate) UniquePtr<ffi::SoundObj>);

unsafe impl Send for Sound {}
unsafe impl Sync for Sound {}

impl Sound {
    /// Decodes a file; the error says why it could not.
    pub fn load(path: impl AsRef<std::path::Path>) -> Result<Self, AudioError> {
        Ok(Self(ffi::sound_load(&path.as_ref().to_string_lossy())?))
    }

    /// Interleaved float frames of `channels` channels at `sample_rate` (1 to 384 000 Hz).
    pub fn from_pcm(channels: u32, sample_rate: u32, interleaved: &[f32]) -> Result<Self, AudioError> {
        Ok(Self(ffi::sound_from_pcm(channels, sample_rate, interleaved)?))
    }

    pub fn channels(&self) -> u32 {
        ffi::sound_channels(&self.0)
    }

    pub fn sample_rate(&self) -> u32 {
        ffi::sound_sample_rate(&self.0)
    }

    pub fn frames(&self) -> u64 {
        ffi::sound_frames(&self.0)
    }

    pub fn duration_seconds(&self) -> f64 {
        self.frames() as f64 / f64::from(self.sample_rate().max(1))
    }
}

/// A node of a [`Graph`].
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct NodeId(u32);

// ---- voice markers, loops, events and engine-level mixing ----------------------------------------------------------------------------------

/// A marker on a voice, by the id [`Audio::add_marker`] returned.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct MarkerId(u32);

/// What playback does on reaching a marker.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub enum MarkerAction {
    /// Just report it as a [`VoiceEventKind::MarkerHit`].
    #[default]
    Report,
    /// Continue from `jump_seconds`.
    Jump { jump_seconds: f64 },
    /// End the voice here.
    Stop,
    /// Pause the voice here.
    Pause,
    /// Fade the voice out and end it.
    FadeStop,
}

/// A named point in a voice's timeline.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Marker {
    pub seconds: f64,
    pub action: MarkerAction,
    /// Make a jump sample-accurate.
    pub seamless: bool,
    /// How often it may fire; `None` for always.
    pub max_triggers: Option<u32>,
    /// Report each crossing as a [`VoiceEventKind::MarkerHit`].
    pub fire_event: bool,
}

impl Marker {
    /// A marker at `seconds` that only reports.
    pub fn at(seconds: f64) -> Self {
        Self { seconds, action: MarkerAction::Report, seamless: false, max_triggers: None, fire_event: true }
    }
}

/// What happened to a voice.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum VoiceEventKind {
    /// A scheduled voice began sounding.
    Started,
    /// Playback crossed a marker.
    MarkerHit,
    /// A jump marker or a seek moved playback.
    Jumped,
    /// A loop region wrapped.
    Looped,
    /// A pause marker paused the voice.
    Paused,
    /// The voice ended (source exhausted, a stop marker, or stopped).
    Finished,
}

/// One event from [`Audio::take_voice_events`].
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct VoiceEvent {
    pub voice: Voice,
    pub kind: VoiceEventKind,
    /// For [`VoiceEventKind::MarkerHit`], the marker; `None` otherwise.
    pub marker: Option<MarkerId>,
    pub position_seconds: f64,
}

impl Audio {
    /// Moves playback of a voice to `seconds`.
    pub fn seek(&self, voice: Voice, seconds: f64) {
        ffi::voice_seek(&self.0, voice.0, seconds);
    }

    /// Eases the voice's volume to `target` over `seconds`.
    pub fn fade_volume(&self, voice: Voice, target: f32, seconds: f32) {
        ffi::voice_fade_volume(&self.0, voice.0, target, seconds);
    }

    /// Eases the voice's pitch (a ratio, 1 is the source's own) to `target` over `seconds`.
    pub fn fade_pitch(&self, voice: Voice, target: f32, seconds: f32) {
        ffi::voice_fade_pitch(&self.0, voice.0, target, seconds);
    }

    /// Pitch as semitones from the source's own (12 is an octave up).
    pub fn set_pitch_semitones(&self, voice: Voice, semitones: f32) {
        if semitones.is_finite() {
            ffi::voice_set_pitch(&self.0, voice.0, (semitones / 12.0).exp2());
        }
    }

    /// Loops the region from `start_seconds` to `end_seconds`, `count` times (`None` for forever). False when the region is empty or not finite.
    pub fn set_loop(&self, voice: Voice, start_seconds: f64, end_seconds: f64, count: Option<u32>) -> bool {
        ffi::voice_set_loop(&self.0, voice.0, start_seconds, end_seconds, count.map_or(-1, |n| n.min(i32::MAX as u32) as i32))
    }

    pub fn clear_loop(&self, voice: Voice) {
        ffi::voice_clear_loop(&self.0, voice.0);
    }

    /// Adds a marker to a voice. `None` when a time is negative or not finite.
    pub fn add_marker(&self, voice: Voice, marker: &Marker) -> Option<MarkerId> {
        let (action, jump_seconds) = match marker.action {
            MarkerAction::Report => (0, 0.0),
            MarkerAction::Jump { jump_seconds } => (1, jump_seconds),
            MarkerAction::Stop => (2, 0.0),
            MarkerAction::Pause => (3, 0.0),
            MarkerAction::FadeStop => (4, 0.0),
        };
        let id = ffi::voice_add_marker(
            &self.0,
            voice.0,
            &ffi::MarkerDesc {
                seconds: marker.seconds,
                action,
                jump_seconds,
                seamless: marker.seamless,
                max_triggers: marker.max_triggers.map_or(-1, |n| n.min(i32::MAX as u32) as i32),
                fire_event: marker.fire_event,
            },
        );
        (id != 0).then_some(MarkerId(id))
    }

    pub fn remove_marker(&self, voice: Voice, marker: MarkerId) {
        ffi::voice_remove_marker(&self.0, voice.0, marker.0);
    }

    pub fn clear_markers(&self, voice: Voice) {
        ffi::voice_clear_markers(&self.0, voice.0);
    }

    /// Lets a marker that used up its triggers fire again, `triggers` more times (`None` for always).
    pub fn reset_marker(&self, voice: Voice, marker: MarkerId, triggers: Option<u32>) {
        ffi::voice_reset_marker(&self.0, voice.0, marker.0, triggers.map_or(-1, |n| n.min(i32::MAX as u32) as i32));
    }

    /// Sets one parameter of the `effect_index`-th effect put on a voice, by the parameter's position.
    pub fn set_voice_effect_parameter(&self, voice: Voice, effect_index: u32, parameter: u32, value: f32) {
        ffi::voice_set_effect_parameter(&self.0, voice.0, effect_index, parameter, value);
    }

    /// Starts or stops keeping voice events for [`take_voice_events`](Self::take_voice_events); off by default. Events are gathered by
    /// [`update`](Self::update); at most 4096 wait, the oldest dropped first.
    pub fn record_voice_events(&self, enabled: bool) {
        ffi::record_voice_events(&self.0, enabled);
    }

    /// Up to `max_count` recorded voice events, oldest first.
    pub fn take_voice_events(&self, max_count: usize) -> Vec<VoiceEvent> {
        ffi::take_voice_events(&self.0, max_count)
            .into_iter()
            .map(|raw| VoiceEvent {
                voice: Voice(raw.voice),
                kind: match raw.kind {
                    0 => VoiceEventKind::Started,
                    1 => VoiceEventKind::MarkerHit,
                    2 => VoiceEventKind::Jumped,
                    3 => VoiceEventKind::Looped,
                    4 => VoiceEventKind::Paused,
                    _ => VoiceEventKind::Finished,
                },
                marker: (raw.kind == 1 && raw.marker_id != 0).then_some(MarkerId(raw.marker_id)),
                position_seconds: raw.position_seconds,
            })
            .collect()
    }

    /// The master volume of an output. False for a missing output or a negative or non-finite volume.
    pub fn set_output_volume(&self, output: u32, volume: f32) -> bool {
        ffi::set_output_volume(&self.0, output, volume)
    }

    /// Lowers `target` by `reduction_db` (a positive number of decibels) while `trigger` is louder than `threshold_db`, easing in over `attack_seconds`
    /// and out over `release_seconds`.
    pub fn add_ducking(&self, target: Bus, trigger: Bus, reduction_db: f32, threshold_db: f32, attack_seconds: f32, release_seconds: f32) {
        ffi::add_ducking(&self.0, target.0, trigger.0, reduction_db, threshold_db, attack_seconds, release_seconds);
    }

    /// A bus that is a reverb: `rt60` seconds to decay, `size` and `damping` (0 to 1) shaping the room. `None` when the numbers are not usable or there
    /// are no buses left.
    pub fn create_reverb_bus(&self, output: u32, name: &str, rt60: f32, size: f32, damping: f32, volume: f32) -> Option<Bus> {
        let id = ffi::bus_create_reverb(&self.0, output, name, rt60, size, damping, volume);
        (id != u32::MAX).then_some(Bus(id))
    }

    /// Sets one parameter of the `effect_index`-th effect on a bus, by the parameter's name.
    pub fn set_bus_effect_parameter(&self, bus: Bus, effect_index: u32, parameter: &str, value: f32) {
        ffi::bus_set_effect_parameter(&self.0, bus.0, effect_index, parameter, value);
    }

    /// The audio clock: seconds of audio mixed so far.
    pub fn clock_seconds(&self) -> f64 {
        ffi::clock_seconds(&self.0)
    }

    /// The most recent `count` (at most 8192) mono-mixed samples of an output, for an oscilloscope or a spectrum display.
    pub fn output_tap(&self, output: u32, count: u32) -> Vec<f32> {
        ffi::output_tap(&self.0, output, count)
    }
}

impl Audio {
    /// Appends an effect to a bus; the engine owns it from here. `false` if the bus does not exist.
    pub fn add_effect(&self, bus: Bus, effect: Effect) -> bool {
        ffi::bus_add_effect_object(&self.0, bus.0, effect.0)
    }

    /// Puts an effect on one voice (consumed): it processes that voice alone, on the voice's own channels, starting with the next block. `false`
    /// if the voice has finished.
    pub fn add_voice_effect(&self, voice: Voice, effect: Effect) -> bool {
        ffi::voice_add_effect_object(&self.0, voice.0, effect.0)
    }

    /// Plays a decoded sound, converted to the engine's rate on the fly; `options.looping` repeats it.
    pub fn play_sound(&self, sound: &Sound, options: &PlayOptions) -> Option<Voice> {
        let desc = ffi::PlayDesc {
            bus: options.bus.map_or(u32::MAX, |b| b.0),
            volume: options.volume,
            pitch: options.pitch,
            spatial: options.spatial,
            position: options.position.to_array(),
        };
        match ffi::sound_play(&self.0, &sound.0, &desc, options.looping) {
            0 => None,
            id => Some(Voice(id)),
        }
    }

    /// Plays a generator of yours (or a graph as a source).
    pub fn play_source(&self, source: &Source, options: &PlayOptions) -> Option<Voice> {
        let desc = ffi::PlayDesc {
            bus: options.bus.map_or(u32::MAX, |b| b.0),
            volume: options.volume,
            pitch: options.pitch,
            spatial: options.spatial,
            position: options.position.to_array(),
        };
        match ffi::source_play(&self.0, &source.0, &desc) {
            0 => None,
            id => Some(Voice(id)),
        }
    }
}

/// Modular routing: effects, generators, mixers, channel matrices, delays, a sidechain ducker and feedback loops wired however you like, then run
/// as one effect ([`as_effect`](Self::as_effect)) or one generator ([`as_source`](Self::as_source)). A connection copies channel `i` to channel `i`
/// (a mono signal feeds every channel of a wider input); use a matrix node to fold or spread. Loops are allowed only through a feedback node, which
/// delays by exactly one block.
///
/// Every node's parameters are listed as `node.parameter` ([`parameter_names`](Self::parameter_names)) and can be set while it runs.
pub struct Graph(UniquePtr<ffi::GraphObj>);

unsafe impl Send for Graph {}

impl Default for Graph {
    fn default() -> Self {
        Self::new()
    }
}

impl Graph {
    pub fn new() -> Self {
        Self(ffi::graph_new())
    }

    fn node(id: u32) -> Option<NodeId> {
        (id != u32::MAX).then_some(NodeId(id))
    }

    /// The n-th input node added is fed by the n-th input of whatever runs the graph (for an effect: the audio on its bus).
    pub fn add_input(&mut self, channels: u32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_input(&self.0, channels, name))
    }

    pub fn add_output(&mut self, channels: u32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_output(&self.0, channels, name))
    }

    /// Adds an effect (consumed) working on `channels` channels. An empty name uses the effect's own.
    pub fn add_effect(&mut self, effect: Effect, channels: u32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_effect(&self.0, effect.0, channels, name))
    }

    /// Adds a generator (shared: you keep it).
    pub fn add_source(&mut self, source: &Source, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_source(&self.0, &source.0, name))
    }

    /// Adds a pushed [`Stream`] as a generator, to mix, duck and process audio from outside.
    pub fn add_stream(&mut self, stream: &Stream, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_stream(&self.0, &stream.0, name))
    }

    pub fn add_mixer(&mut self, channels: u32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_mixer(&self.0, channels, name))
    }

    /// `gains` is row-major `[output][input]` (`outputs * inputs` values).
    pub fn add_matrix(&mut self, inputs: u32, outputs: u32, gains: &[f32], name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_matrix(&self.0, inputs, outputs, gains, name))
    }

    pub fn add_delay(&mut self, channels: u32, max_seconds: f32, seconds: f32, feedback: f32, mix: f32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_delay(&self.0, channels, max_seconds, seconds, feedback, mix, name))
    }

    /// A one-block delay: the way back around a loop.
    pub fn add_feedback(&mut self, channels: u32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_feedback(&self.0, channels, name))
    }

    /// Lowers port 0 while the key on port 1 is above `threshold_db`, by up to `depth_db`.
    pub fn add_ducker(&mut self, channels: u32, threshold_db: f32, depth_db: f32, attack_ms: f32, release_ms: f32, name: &str) -> Option<NodeId> {
        Self::node(ffi::graph_add_ducker(&self.0, channels, threshold_db, depth_db, attack_ms, release_ms, name))
    }

    /// `port` 0 is the signal; port 1 is the key of a ducker or of an effect that accepts a sidechain. `false` for a connection that makes no sense.
    pub fn connect(&mut self, from: NodeId, to: NodeId, port: u32, gain: f32) -> bool {
        ffi::graph_connect(&self.0, from.0, to.0, port, gain)
    }

    pub fn disconnect(&mut self, from: NodeId, to: NodeId, port: u32) -> bool {
        ffi::graph_disconnect(&self.0, from.0, to.0, port)
    }

    /// Orders the nodes; fails (with the nodes involved) on a loop that does not pass through a feedback node.
    pub fn compile(&mut self) -> Result<(), AudioError> {
        Ok(ffi::graph_compile(&self.0)?)
    }

    /// Sets a parameter by its `node.parameter` name; safe while the graph runs. `false` if there is no such parameter.
    pub fn set_parameter(&self, name: &str, value: f32) -> bool {
        ffi::graph_set_parameter(&self.0, name, value)
    }

    /// Every parameter of every node as `node.parameter` (after [`compile`](Self::compile)).
    pub fn parameter_names(&self) -> Vec<String> {
        ffi::graph_parameter_names(&self.0)
    }

    /// Nodes, connections, order, latency and parameters, as JSON.
    pub fn describe(&self) -> String {
        ffi::graph_describe(&self.0)
    }

    /// The graph as an effect with one input and one output; the graph itself stays yours, for parameters.
    pub fn as_effect(&self, name: &str) -> Result<Effect, AudioError> {
        Ok(Effect(ffi::graph_as_effect(&self.0, name)?))
    }

    /// The graph as a generator (no inputs, one output) at the engine's rate.
    pub fn as_source(&self, audio: &Audio) -> Result<Source, AudioError> {
        Ok(Source(ffi::graph_as_source(&audio.0, &self.0)?))
    }
}

/// How a game value becomes an audio value.
#[derive(Debug, Clone, PartialEq)]
pub struct Curve {
    shape: u32,
    points: Vec<f32>,
}

impl Curve {
    /// The identity over `[0, 1]`.
    pub fn identity() -> Self {
        Self::linear(0.0, 1.0, 0.0, 1.0)
    }

    /// `in_min..in_max` mapped linearly onto `out_min..out_max`, clamped at both ends.
    pub fn linear(in_min: f32, in_max: f32, out_min: f32, out_max: f32) -> Self {
        Self { shape: 0, points: vec![in_min, out_min, in_max, out_max] }
    }

    /// Geometric between `out_min` and `out_max` (frequencies, gains): the middle of the input is the geometric mean of the output.
    pub fn logarithmic(in_min: f32, in_max: f32, out_min: f32, out_max: f32) -> Self {
        Self { shape: 3, points: vec![in_min, out_min, in_max, out_max] }
    }

    /// Piecewise through `(x, y)` points (sorted by `x`), straight between them.
    pub fn through(points: &[(f32, f32)]) -> Self {
        Self { shape: 0, points: points.iter().flat_map(|&(x, y)| [x, y]).collect() }
    }

    /// The same points joined smoothly (no corners).
    pub fn smooth(mut self) -> Self {
        self.shape = 1;
        self
    }

    /// The same points held until the next one.
    pub fn stepped(mut self) -> Self {
        self.shape = 2;
        self
    }

    fn desc(&self) -> ffi::CurveDesc {
        ffi::CurveDesc { shape: self.shape, points: self.points.clone() }
    }
}

/// A game parameter.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct ParameterId(u32);

/// A mapping from a game parameter onto an audio target.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct BindingId(u32);

/// Game-state parameter mappings: the game sets named values (speed, health, wind), and the audio follows through curves, with optional smoothing,
/// onto bus volumes, effect parameters, voices, graphs and closures. `set` is a lock-free store from any thread; [`update`](Self::update) once a
/// frame applies what changed. Keep the [`Audio`] alive for as long as this exists.
pub struct GameParameters(UniquePtr<ffi::ParametersObj>);

unsafe impl Send for GameParameters {}
// `set` / `get` are lock-free and take `&self`; binding and updating are not meant to race with each other, but they are guarded inside.
unsafe impl Sync for GameParameters {}

impl GameParameters {
    pub fn new(audio: &Audio) -> Self {
        Self(ffi::parameters_new(&audio.0))
    }

    /// Defines (or finds) a parameter; values are clamped to `minimum..=maximum`.
    pub fn define(&self, name: &str, minimum: f32, maximum: f32, default_value: f32) -> Option<ParameterId> {
        match ffi::parameters_define(&self.0, name, minimum, maximum, default_value) {
            u32::MAX => None,
            id => Some(ParameterId(id)),
        }
    }

    /// Lock-free. `false` for an unknown parameter or a non-finite value.
    pub fn set(&self, id: ParameterId, value: f32) -> bool {
        ffi::parameters_set(&self.0, id.0, value)
    }

    pub fn set_named(&self, name: &str, value: f32) -> bool {
        ffi::parameters_set_named(&self.0, name, value)
    }

    pub fn get(&self, id: ParameterId) -> f32 {
        ffi::parameters_get(&self.0, id.0)
    }

    fn binding(id: u32) -> Option<BindingId> {
        (id != 0).then_some(BindingId(id))
    }

    pub fn bind_bus_volume(&self, id: ParameterId, bus: Bus, curve: &Curve, smoothing_seconds: f32) -> Option<BindingId> {
        Self::binding(ffi::parameters_bind_bus_volume(&self.0, id.0, bus.0, &curve.desc(), smoothing_seconds))
    }

    /// Effect number `effect_index` on `bus`, one of its parameters by name.
    pub fn bind_bus_effect(&self, id: ParameterId, bus: Bus, effect_index: u32, effect_parameter: &str, curve: &Curve, smoothing_seconds: f32) -> Option<BindingId> {
        Self::binding(ffi::parameters_bind_bus_effect(&self.0, id.0, bus.0, effect_index, effect_parameter, &curve.desc(), smoothing_seconds))
    }

    /// A voice's volume or pitch; the mapping drops itself when the voice finishes.
    pub fn bind_voice_volume(&self, id: ParameterId, voice: Voice, curve: &Curve, smoothing_seconds: f32) -> Option<BindingId> {
        Self::binding(ffi::parameters_bind_voice_volume(&self.0, id.0, voice.0, &curve.desc(), smoothing_seconds))
    }

    pub fn bind_voice_pitch(&self, id: ParameterId, voice: Voice, curve: &Curve, smoothing_seconds: f32) -> Option<BindingId> {
        Self::binding(ffi::parameters_bind_voice_pitch(&self.0, id.0, voice.0, &curve.desc(), smoothing_seconds))
    }

    /// A graph parameter (`node.parameter`, after the graph is compiled).
    pub fn bind_graph(&self, id: ParameterId, graph: &Graph, graph_parameter: &str, curve: &Curve, smoothing_seconds: f32) -> Option<BindingId> {
        Self::binding(ffi::parameters_bind_graph(&self.0, id.0, &graph.0, graph_parameter, &curve.desc(), smoothing_seconds))
    }

    /// Anything else: your closure gets the mapped, smoothed value on the thread that calls [`update`](Self::update).
    pub fn bind_callback(&self, id: ParameterId, callback: impl FnMut(f32) + Send + 'static, curve: &Curve, smoothing_seconds: f32) -> Option<BindingId> {
        Self::binding(ffi::parameters_bind_callback(&self.0, id.0, Box::new(ParameterCallbackBox(Box::new(callback))), &curve.desc(), smoothing_seconds))
    }

    pub fn unbind(&self, binding: BindingId) -> bool {
        ffi::parameters_unbind(&self.0, binding.0)
    }

    /// Smooths and applies every mapping that moved. Call once a frame; `dt` is the frame time in seconds.
    pub fn update(&self, dt: f32) {
        ffi::parameters_update(&self.0, dt);
    }

    /// Every parameter with its value, range and mappings, as JSON.
    pub fn describe(&self) -> String {
        ffi::parameters_describe(&self.0)
    }
}
