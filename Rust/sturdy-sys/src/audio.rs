//! Raw `cxx` bindings for the engine's audio package (`Audio/*`) as a standalone system: an `AudioEngine` with a device behind it,
//! streams you push audio into (a voice call, a music service, a decoder: the engine cannot tell them apart), buses to group and
//! meter voices, and voice control. It needs no `Engine` and no window.
//!
//! Layout codes: 0 stereo, 1 mono, 2 quad, 3 5.1, 4 7.1 (`system_new`); for streams 0 is "the conventional layout for the channel
//! count", 1 discrete, 2 mono, 3 stereo, 4 quad, 5 5.1, 6 7.1. The safe wrappers live in `sturdy::audio`.

#[cxx::bridge(namespace = "sturdy_rs::audio")]
pub mod ffi {
    #[derive(Debug, Clone, PartialEq)]
    struct SystemInfoDesc {
        /// The audio system the device runs on ("PulseAudio", "PipeWire", "ALSA", "WASAPI", ...); empty when headless.
        backend: String,
        /// No audio system could be opened: the engine runs but nothing is audible.
        silent: bool,
        sample_rate: u32,
        block_frames: u32,
        /// Seconds between a sample being mixed and leaving the speakers.
        output_latency_seconds: f64,
        output_channels: u32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct StreamStatsDesc {
        buffered_seconds: f64,
        underruns: u64,
        dropped_frames: u64,
        overflowed_frames: u64,
        rate_adjustment: f64,
    }

    /// One thing that happened to a voice (`SFT::Audio::VoiceEvent`).
    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct VoiceEventDesc {
        voice: u64,
        /// 0 started, 1 marker hit, 2 jumped, 3 looped, 4 paused, 5 finished.
        kind: u8,
        marker_id: u32,
        position_seconds: f64,
    }

    /// A marker on a voice (`SFT::Audio::MarkerSpec`, minus the id the engine hands back).
    #[derive(Debug, Clone, Copy, PartialEq)]
    struct MarkerDesc {
        seconds: f64,
        /// 0 report only, 1 jump to `jump_seconds`, 2 stop, 3 pause, 4 fade out and stop.
        action: u8,
        jump_seconds: f64,
        seamless: bool,
        /// Negative for always.
        max_triggers: i32,
        fire_event: bool,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct PlayDesc {
        /// `u32::MAX` plays on the primary output's master bus.
        bus: u32,
        volume: f32,
        pitch: f32,
        /// Placed in the world at `position` (otherwise heard as it arrived: stereo stays stereo).
        spatial: bool,
        position: [f32; 3],
    }

    #[derive(Debug, Clone, PartialEq)]
    struct DeviceDesc {
        name: String,
        is_default: bool,
        /// Highest channel count the device reports (0 when unknown).
        max_channels: u32,
        /// Native sample rates it lists (empty when it only says "anything").
        sample_rates: Vec<u32>,
    }

    #[derive(Debug, Clone, PartialEq)]
    struct EffectParamDesc {
        name: String,
        value: f32,
    }

    /// A parameter of an effect you wrote.
    #[derive(Debug, Clone, PartialEq)]
    struct ParameterDefDesc {
        name: String,
        unit: String,
        minimum: f32,
        maximum: f32,
        default_value: f32,
        logarithmic: bool,
    }

    /// A mapping curve: `shape` is 0 linear, 1 smooth, 2 step, 3 logarithmic; `points` are `x, y` pairs.
    #[derive(Debug, Clone, PartialEq)]
    struct CurveDesc {
        shape: u32,
        points: Vec<f32>,
    }

    extern "Rust" {
        /// An effect written in Rust (`Box<dyn EffectNode>`), called from the audio thread.
        type EffectNodeBox;
        /// A generator written in Rust (`Box<dyn SourceNode>`), called from the audio thread.
        type SourceNodeBox;
        /// A closure that receives a mapped game value.
        type ParameterCallbackBox;

        fn effect_node_prepare(node: &mut EffectNodeBox, sample_rate: f32, channels: u32, max_frames: u32);
        /// `data` is `channels` planes of `frames` samples each, back to back (channel `c` starts at `c * frames`).
        unsafe fn effect_node_process(node: &mut EffectNodeBox, data: *mut f32, channels: u32, frames: u32);
        /// The same with a key of `key_channels` planes of `frames` samples.
        unsafe fn effect_node_process_keyed(node: &mut EffectNodeBox, data: *mut f32, channels: u32, frames: u32, key: *const f32, key_channels: u32);
        fn effect_node_reset(node: &mut EffectNodeBox);
        fn effect_node_set_parameter(node: &mut EffectNodeBox, index: u32, value: f32);
        fn effect_node_latency(node: &EffectNodeBox) -> u32;
        fn effect_node_tail(node: &EffectNodeBox) -> u32;
        fn effect_node_accepts_sidechain(node: &EffectNodeBox) -> bool;
        unsafe fn source_node_read(node: &mut SourceNodeBox, data: *mut f32, channels: u32, frames: u32) -> u32;
        fn source_node_finished(node: &SourceNodeBox) -> bool;
        fn parameter_callback_call(callback: &mut ParameterCallbackBox, value: f32);
    }

    unsafe extern "C++" {
        include!("sturdy_rs/audio.hpp");

        /// An effect not yet placed anywhere (a catalog effect, one of yours, or a graph as an effect).
        type EffectObj;
        /// A generator not yet playing (one of yours, or a graph as a source).
        type SourceObj;
        /// A routing graph.
        type GraphObj;
        /// Game-state parameter mappings.
        type ParametersObj;

        /// A catalog effect by token ("compressor", "doppler", ...) with named parameters.
        fn effect_new_catalog(kind: &str, params: &[EffectParamDesc]) -> Result<UniquePtr<EffectObj>>;
        /// An effect of your own. `sidechain` says whether `effect_node_process_keyed` should be used when a key is connected.
        fn effect_new_custom(name: &str, parameters: &[ParameterDefDesc], node: Box<EffectNodeBox>, sidechain: bool) -> UniquePtr<EffectObj>;
        /// The effect goes on `bus` (consumed); false if the bus does not exist.
        fn bus_add_effect_object(system: &SystemBox, bus: u32, effect: UniquePtr<EffectObj>) -> bool;
        /// The effect goes on one voice (consumed); false if the voice has finished.
        fn voice_add_effect_object(system: &SystemBox, voice: u64, effect: UniquePtr<EffectObj>) -> bool;

        fn source_new_custom(channels: u32, sample_rate: u32, live: bool, node: Box<SourceNodeBox>) -> Result<UniquePtr<SourceObj>>;
        /// A synthesis patch from JSON (see `SFT::Audio::load_patch_json` for the node types), at the engine's rate. Fails with the mistake named.
        fn source_new_patch(system: &SystemBox, json: &str) -> Result<UniquePtr<SourceObj>>;
        /// The same, with the sounds a `granular` node can name (added to `resolver` by name).
        fn source_new_patch_resolved(system: &SystemBox, json: &str, resolver: &ResolverObj) -> Result<UniquePtr<SourceObj>>;

        /// A decoded sound (shared with the voices that play it).
        type SoundObj;
        /// Sounds a patch may name.
        type ResolverObj;
        /// Decodes a file (WAV, FLAC, MP3, Ogg, Opus, AIFF, ...); fails with the reason.
        fn sound_load(path: &str) -> Result<UniquePtr<SoundObj>>;
        /// Interleaved float frames of `channels` channels at `sample_rate`.
        fn sound_from_pcm(channels: u32, sample_rate: u32, interleaved: &[f32]) -> Result<UniquePtr<SoundObj>>;
        fn sound_channels(sound: &SoundObj) -> u32;
        fn sound_sample_rate(sound: &SoundObj) -> u32;
        fn sound_frames(sound: &SoundObj) -> u64;
        fn sound_play(system: &SystemBox, sound: &SoundObj, desc: &PlayDesc, looping: bool) -> u64;
        fn resolver_new() -> UniquePtr<ResolverObj>;
        fn resolver_add(resolver: &ResolverObj, name: &str, sound: &SoundObj);
        /// A control of a patch (a `param` node) or of a graph played as a source; false if there is no such control or source kind.
        fn source_set_parameter(source: &SourceObj, name: &str, value: f32) -> bool;
        fn source_describe(source: &SourceObj) -> String;
        fn source_play(system: &SystemBox, source: &SourceObj, desc: &PlayDesc) -> u64;

        fn graph_new() -> UniquePtr<GraphObj>;
        fn graph_add_input(graph: &GraphObj, channels: u32, name: &str) -> u32;
        fn graph_add_output(graph: &GraphObj, channels: u32, name: &str) -> u32;
        fn graph_add_effect(graph: &GraphObj, effect: UniquePtr<EffectObj>, channels: u32, name: &str) -> u32;
        fn graph_add_source(graph: &GraphObj, source: &SourceObj, name: &str) -> u32;
        fn graph_add_stream(graph: &GraphObj, stream: &StreamBox, name: &str) -> u32;
        fn graph_add_mixer(graph: &GraphObj, channels: u32, name: &str) -> u32;
        fn graph_add_matrix(graph: &GraphObj, inputs: u32, outputs: u32, gains: &[f32], name: &str) -> u32;
        fn graph_add_delay(graph: &GraphObj, channels: u32, max_seconds: f32, seconds: f32, feedback: f32, mix: f32, name: &str) -> u32;
        fn graph_add_feedback(graph: &GraphObj, channels: u32, name: &str) -> u32;
        fn graph_add_ducker(graph: &GraphObj, channels: u32, threshold_db: f32, depth_db: f32, attack_ms: f32, release_ms: f32, name: &str) -> u32;
        fn graph_connect(graph: &GraphObj, from: u32, to: u32, port: u32, gain: f32) -> bool;
        fn graph_disconnect(graph: &GraphObj, from: u32, to: u32, port: u32) -> bool;
        /// Fails with the reason (a loop without a feedback node).
        fn graph_compile(graph: &GraphObj) -> Result<()>;
        fn graph_set_parameter(graph: &GraphObj, name: &str, value: f32) -> bool;
        fn graph_parameter_names(graph: &GraphObj) -> Vec<String>;
        fn graph_describe(graph: &GraphObj) -> String;
        /// The graph (shared) as an effect with one input and one output.
        fn graph_as_effect(graph: &GraphObj, name: &str) -> Result<UniquePtr<EffectObj>>;
        /// The graph (shared) as a generator at the engine's rate.
        fn graph_as_source(system: &SystemBox, graph: &GraphObj) -> Result<UniquePtr<SourceObj>>;

        fn parameters_new(system: &SystemBox) -> UniquePtr<ParametersObj>;
        fn parameters_define(parameters: &ParametersObj, name: &str, minimum: f32, maximum: f32, default_value: f32) -> u32;
        fn parameters_set(parameters: &ParametersObj, id: u32, value: f32) -> bool;
        fn parameters_set_named(parameters: &ParametersObj, name: &str, value: f32) -> bool;
        fn parameters_get(parameters: &ParametersObj, id: u32) -> f32;
        /// Each bind returns the binding id, or 0 when it could not be made.
        fn parameters_bind_bus_volume(parameters: &ParametersObj, id: u32, bus: u32, curve: &CurveDesc, smoothing_seconds: f32) -> u32;
        fn parameters_bind_bus_effect(parameters: &ParametersObj, id: u32, bus: u32, effect_index: u32, effect_parameter: &str, curve: &CurveDesc, smoothing_seconds: f32) -> u32;
        fn parameters_bind_voice_volume(parameters: &ParametersObj, id: u32, voice: u64, curve: &CurveDesc, smoothing_seconds: f32) -> u32;
        fn parameters_bind_voice_pitch(parameters: &ParametersObj, id: u32, voice: u64, curve: &CurveDesc, smoothing_seconds: f32) -> u32;
        fn parameters_bind_graph(parameters: &ParametersObj, id: u32, graph: &GraphObj, graph_parameter: &str, curve: &CurveDesc, smoothing_seconds: f32) -> u32;
        fn parameters_bind_callback(parameters: &ParametersObj, id: u32, callback: Box<ParameterCallbackBox>, curve: &CurveDesc, smoothing_seconds: f32) -> u32;
        fn parameters_unbind(parameters: &ParametersObj, binding: u32) -> bool;
        fn parameters_update(parameters: &ParametersObj, dt: f32);
        fn parameters_describe(parameters: &ParametersObj) -> String;
    }

    unsafe extern "C++" {
        include!("sturdy_rs/audio.hpp");

        /// An `SFT::Audio::AudioEngine` and the device sink driving it.
        type SystemBox;
        /// An `SFT::Audio::LiveSource`: audio you push, played by a voice.
        type StreamBox;
        /// A microphone or audio interface (`SFT::Audio::CaptureDevice`) with a tap you read from.
        type CaptureBox;

        fn playback_devices() -> Vec<DeviceDesc>;
        fn capture_devices() -> Vec<DeviceDesc>;

        /// Starts an engine (and, unless `headless`, a device: `device` by name from `playback_devices`, or the default when empty).
        /// A machine with no audio system still gets an engine on the Null backend (`silent` in the info) rather than an error;
        /// an unknown device name is an error.
        /// One output per entry of `layouts` (output 0 drives the clock); `devices[i]` is output `i`'s device by name, or empty for the
        /// default (output 0) / nothing (the others). Several outputs on several devices is how each person can be sent to their own.
        fn system_new(layouts: &[u32], devices: &Vec<String>, sample_rate: u32, block_frames: u32, headless: bool) -> Result<UniquePtr<SystemBox>>;
        fn system_info(system: &SystemBox) -> SystemInfoDesc;
        fn system_output_count(system: &SystemBox) -> u32;
        /// Headless only: mixes `frames` frames of `output` into `out` (interleaved); does nothing if `out` is too short.
        fn system_pull(system: &SystemBox, output: u32, out: &mut [f32], frames: u32);

        // ---- introspection: JSON documents, same field names as the C ABI (see `sturdy_audio_describe_json`) ----
        /// The engine: format, limits, live counters, every output and every bus with its effect chain.
        fn system_describe(system: &SystemBox) -> String;
        /// An output / bus / voice, or an empty string when there is no such thing (a finished voice, an unknown id).
        fn output_describe(system: &SystemBox, output: u32) -> String;
        fn bus_describe(system: &SystemBox, bus: u32) -> String;
        fn voice_describe(system: &SystemBox, voice: u64) -> String;
        fn voice_ids(system: &SystemBox) -> Vec<u64>;
        fn bus_ids(system: &SystemBox) -> Vec<u32>;
        fn stream_describe(stream: &StreamBox) -> String;
        fn capture_describe(capture: &CaptureBox) -> String;
        /// Every catalog effect with its parameters (range, unit, default, choices).
        fn effect_catalog() -> String;

        fn bus_master(system: &SystemBox, output: u32) -> u32;
        /// `parent` of `u32::MAX` is the output's master. Returns `u32::MAX` if the bus could not be made.
        fn bus_create(system: &SystemBox, output: u32, name: &str, parent: u32, volume: f32) -> u32;
        fn bus_set_volume(system: &SystemBox, bus: u32, volume: f32);
        fn bus_set_muted(system: &SystemBox, bus: u32, muted: bool);
        /// `[peak, rms]` of the last mixed block.
        fn bus_levels(system: &SystemBox, bus: u32) -> [f32; 2];
        /// Appends a catalog effect ("compressor", "equalizer", "limiter", "noise_reduction", ...) to a bus; false if the kind or a
        /// parameter name is unknown.
        fn bus_add_effect(system: &SystemBox, bus: u32, kind: &str, params: &[EffectParamDesc]) -> bool;
        fn effect_kinds() -> Vec<String>;

        /// Opens a microphone. `sample_rate` 0 takes the device's, `channels` 0 takes everything it offers.
        fn capture_start(device: &str, sample_rate: u32, channels: u32, buffer_seconds: f32) -> Result<UniquePtr<CaptureBox>>;
        fn capture_channels(capture: &CaptureBox) -> u32;
        fn capture_sample_rate(capture: &CaptureBox) -> u32;
        fn capture_device_name(capture: &CaptureBox) -> String;
        /// Reads up to `out.len() / channels` interleaved frames the microphone has captured since the last read; returns how many.
        fn capture_read(capture: &CaptureBox, out: &mut [f32]) -> usize;
        /// Highest absolute sample of a channel since the last call.
        fn capture_peak(capture: &CaptureBox, channel: u32) -> f32;
        fn capture_dropped_samples(capture: &CaptureBox) -> u64;
        /// Plays the microphone through the engine (monitoring, effects chains); 0 if no voice could start.
        fn play_capture(system: &SystemBox, capture: &CaptureBox, desc: &PlayDesc) -> u64;

        fn stream_new(
            system: &SystemBox,
            channels: u32,
            sample_rate: u32,
            buffer_seconds: f32,
            prefill_seconds: f32,
            max_latency_seconds: f32,
            adaptive: bool,
            layout: u32,
        ) -> Result<UniquePtr<StreamBox>>;
        fn stream_push(stream: &StreamBox, interleaved: &[f32]) -> usize;
        fn stream_push_i16(stream: &StreamBox, interleaved: &[i16]) -> usize;
        fn stream_close(stream: &StreamBox);
        fn stream_stats(stream: &StreamBox) -> StreamStatsDesc;
        fn stream_channels(stream: &StreamBox) -> u32;

        /// Plays the stream; 0 if the engine could not start another voice.
        fn play_stream(system: &SystemBox, stream: &StreamBox, desc: &PlayDesc) -> u64;
        fn voice_stop(system: &SystemBox, voice: u64, fade_seconds: f32);
        fn voice_set_volume(system: &SystemBox, voice: u64, volume: f32);
        fn voice_set_pitch(system: &SystemBox, voice: u64, pitch: f32);
        fn voice_set_position(system: &SystemBox, voice: u64, position: [f32; 3], velocity: [f32; 3]);
        fn voice_set_paused(system: &SystemBox, voice: u64, paused: bool);
        fn voice_seek(system: &SystemBox, voice: u64, seconds: f64);
        fn voice_fade_volume(system: &SystemBox, voice: u64, target: f32, seconds: f32);
        fn voice_fade_pitch(system: &SystemBox, voice: u64, target: f32, seconds: f32);
        /// Loops [`start`, `end`) `count` times (negative for forever); false when the region is empty or not finite.
        fn voice_set_loop(system: &SystemBox, voice: u64, start_seconds: f64, end_seconds: f64, count: i32) -> bool;
        fn voice_clear_loop(system: &SystemBox, voice: u64);
        /// Adds a marker and returns its id (never 0); 0 when the numbers are not finite.
        fn voice_add_marker(system: &SystemBox, voice: u64, marker: &MarkerDesc) -> u32;
        fn voice_remove_marker(system: &SystemBox, voice: u64, marker_id: u32);
        fn voice_clear_markers(system: &SystemBox, voice: u64);
        /// Lets a marker that used up its triggers fire again (`triggers` negative for always).
        fn voice_reset_marker(system: &SystemBox, voice: u64, marker_id: u32, triggers: i32);
        /// Sets one parameter of the `effect_index`-th effect on a voice, by the parameter's position.
        fn voice_set_effect_parameter(system: &SystemBox, voice: u64, effect_index: u32, parameter: u32, value: f32);
        /// Keeps the voice events `system_update` sees, for `take_voice_events`; turning it off drops what was waiting.
        fn record_voice_events(system: &SystemBox, enabled: bool);
        fn take_voice_events(system: &SystemBox, max_count: usize) -> Vec<VoiceEventDesc>;

        fn set_output_volume(system: &SystemBox, output: u32, volume: f32) -> bool;
        fn add_ducking(system: &SystemBox, target_bus: u32, trigger_bus: u32, reduction_db: f32, threshold_db: f32, attack_seconds: f32, release_seconds: f32);
        /// `u32::MAX` when the bus could not be made.
        fn bus_create_reverb(system: &SystemBox, output: u32, name: &str, rt60: f32, size: f32, damping: f32, volume: f32) -> u32;
        fn bus_set_effect_parameter(system: &SystemBox, bus: u32, effect_index: u32, parameter: &str, value: f32);
        fn clock_seconds(system: &SystemBox) -> f64;
        /// The most recent `count` (at most 8192) mono-mixed samples of an output.
        fn output_tap(system: &SystemBox, output: u32, count: u32) -> Vec<f32>;
        /// `rotation` is `[x, y, z, w]`.
        fn set_listener(system: &SystemBox, position: [f32; 3], rotation: [f32; 4], velocity: [f32; 3]);
        /// One frame of the audio world: sets the listener (position, rotation `x y z w`), hands the spatial voices to the acoustics provider, advances the
        /// physical reverbs, collects finished voices and runs callbacks. `delta_seconds` is the time since the last call (it gives the listener its velocity).
        fn system_update(system: &SystemBox, delta_seconds: f32, position: [f32; 3], rotation: [f32; 4]);
    }
}

// ---- nodes written in Rust ------------------------------------------------------------------------------------------------------------------
//
// The engine calls these from its audio thread. A node must not allocate, lock, block, do I/O or call back into the engine there: do that in
// `prepare`, which runs on the game thread before the node goes live. A panic inside a node is caught (it must not unwind into the audio
// thread): that block is passed through unprocessed (effects) or silent (sources).

use std::panic::{catch_unwind, AssertUnwindSafe};

/// A block of audio the engine hands a node: `channels` planes of `frames` samples, planar (every channel is one contiguous run).
pub struct Block<'a> {
    data: &'a mut [f32],
    channels: usize,
    frames: usize,
}

impl<'a> Block<'a> {
    fn new(data: &'a mut [f32], channels: usize, frames: usize) -> Self {
        Self { data, channels, frames }
    }

    pub fn channels(&self) -> usize {
        self.channels
    }

    /// Samples per channel.
    pub fn frames(&self) -> usize {
        self.frames
    }

    pub fn channel(&self, channel: usize) -> &[f32] {
        &self.data[channel * self.frames..(channel + 1) * self.frames]
    }

    pub fn channel_mut(&mut self, channel: usize) -> &mut [f32] {
        &mut self.data[channel * self.frames..(channel + 1) * self.frames]
    }

    /// Every channel in turn.
    pub fn channels_mut(&mut self) -> impl Iterator<Item = &mut [f32]> {
        let frames = self.frames.max(1);
        self.data.chunks_mut(frames)
    }

    pub fn fill(&mut self, value: f32) {
        self.data.fill(value);
    }
}

/// A sidechain key: read-only planes, laid out like a [`Block`].
pub struct KeyBlock<'a> {
    data: &'a [f32],
    channels: usize,
    frames: usize,
}

impl<'a> KeyBlock<'a> {
    pub fn channels(&self) -> usize {
        self.channels
    }

    pub fn frames(&self) -> usize {
        self.frames
    }

    pub fn channel(&self, channel: usize) -> &[f32] {
        &self.data[channel.min(self.channels.saturating_sub(1)) * self.frames..][..self.frames]
    }
}

/// An effect: audio in, audio out, in place. Give it to the engine with `Audio::add_bus_effect_node` or put it in a `Graph`.
pub trait EffectNode: Send + 'static {
    /// On the game thread, before the node runs (and again if the format changes): allocate buffers here.
    fn prepare(&mut self, _sample_rate: f32, _channels: u32, _max_frames: u32) {}
    /// Processes `block` in place (audio thread, real time).
    fn process(&mut self, block: &mut Block<'_>);
    /// With a sidechain key connected; the default ignores the key. Only called when the node was created with a sidechain.
    fn process_keyed(&mut self, block: &mut Block<'_>, _key: &KeyBlock<'_>) {
        self.process(block);
    }
    /// Forget all history (filter state, delay lines).
    fn reset(&mut self) {}
    /// A parameter changed (always inside its range): the host clamps first. Called on the audio thread, between blocks.
    fn set_parameter(&mut self, _index: usize, _value: f32) {}
    /// Frames of look-ahead, and frames the node keeps sounding after its input stops.
    fn latency_frames(&self) -> u32 {
        0
    }
    fn tail_frames(&self) -> u32 {
        0
    }
}

/// A generator: audio out.
pub trait SourceNode: Send + 'static {
    /// Fills `block` and returns how many frames it wrote (fewer than `block.frames()` ends the source, unless it was created `live`).
    fn read(&mut self, block: &mut Block<'_>) -> usize;
    fn finished(&self) -> bool {
        false
    }
}

pub struct EffectNodeBox(pub Box<dyn EffectNode>);
pub struct SourceNodeBox(pub Box<dyn SourceNode>);
pub struct ParameterCallbackBox(pub Box<dyn FnMut(f32) + Send>);

fn effect_node_prepare(node: &mut EffectNodeBox, sample_rate: f32, channels: u32, max_frames: u32) {
    let _ = catch_unwind(AssertUnwindSafe(|| node.0.prepare(sample_rate, channels, max_frames)));
}

/// # Safety
/// `data` points at `channels * frames` samples, exclusively ours for the call (the engine guarantees it).
unsafe fn effect_node_process(node: &mut EffectNodeBox, data: *mut f32, channels: u32, frames: u32) {
    if data.is_null() || channels == 0 || frames == 0 {
        return;
    }
    let slice = unsafe { std::slice::from_raw_parts_mut(data, channels as usize * frames as usize) };
    let mut block = Block::new(slice, channels as usize, frames as usize);
    let _ = catch_unwind(AssertUnwindSafe(|| node.0.process(&mut block)));
}

/// # Safety
/// As `effect_node_process`, and `key` points at `key_channels * frames` samples.
unsafe fn effect_node_process_keyed(node: &mut EffectNodeBox, data: *mut f32, channels: u32, frames: u32, key: *const f32, key_channels: u32) {
    if data.is_null() || key.is_null() || channels == 0 || frames == 0 || key_channels == 0 {
        return;
    }
    let slice = unsafe { std::slice::from_raw_parts_mut(data, channels as usize * frames as usize) };
    let key_slice = unsafe { std::slice::from_raw_parts(key, key_channels as usize * frames as usize) };
    let mut block = Block::new(slice, channels as usize, frames as usize);
    let key_block = KeyBlock { data: key_slice, channels: key_channels as usize, frames: frames as usize };
    let _ = catch_unwind(AssertUnwindSafe(|| node.0.process_keyed(&mut block, &key_block)));
}

fn effect_node_reset(node: &mut EffectNodeBox) {
    let _ = catch_unwind(AssertUnwindSafe(|| node.0.reset()));
}

fn effect_node_set_parameter(node: &mut EffectNodeBox, index: u32, value: f32) {
    let _ = catch_unwind(AssertUnwindSafe(|| node.0.set_parameter(index as usize, value)));
}

fn effect_node_latency(node: &EffectNodeBox) -> u32 {
    catch_unwind(AssertUnwindSafe(|| node.0.latency_frames())).unwrap_or(0)
}

fn effect_node_tail(node: &EffectNodeBox) -> u32 {
    catch_unwind(AssertUnwindSafe(|| node.0.tail_frames())).unwrap_or(0)
}

fn effect_node_accepts_sidechain(_node: &EffectNodeBox) -> bool {
    true
}

/// # Safety
/// `data` points at `channels * frames` samples, exclusively ours for the call.
unsafe fn source_node_read(node: &mut SourceNodeBox, data: *mut f32, channels: u32, frames: u32) -> u32 {
    if data.is_null() || channels == 0 || frames == 0 {
        return 0;
    }
    let slice = unsafe { std::slice::from_raw_parts_mut(data, channels as usize * frames as usize) };
    let mut block = Block::new(slice, channels as usize, frames as usize);
    catch_unwind(AssertUnwindSafe(|| node.0.read(&mut block))).unwrap_or(0).min(frames as usize) as u32
}

fn source_node_finished(node: &SourceNodeBox) -> bool {
    catch_unwind(AssertUnwindSafe(|| node.0.finished())).unwrap_or(true)
}

fn parameter_callback_call(callback: &mut ParameterCallbackBox, value: f32) {
    let _ = catch_unwind(AssertUnwindSafe(|| (callback.0)(value)));
}
