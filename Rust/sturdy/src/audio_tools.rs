//! Audio tools for offline work and music: signal analysis beyond [`crate::acoustics::analysis`] (mel spectrograms, MFCCs, chromagrams, spectral peaks,
//! power spectral density, correlation, convolution, the analytic envelope, cepstrum, DCT, pitch tracks), tempo maps, a music player that crossfades and
//! quantises to the beat, sound cues with variations, and waveform and spectrogram images.
//!
//! The analysis functions take mono samples; mix down or pick a channel first. Errors are [`AudioError`]s carrying the reason.
//!
//! ```
//! use sturdy::audio_tools::{chromagram, StftOptions, TempoMap};
//!
//! let a440: Vec<f32> = (0..48_000).map(|i| (i as f32 * 440.0 * std::f32::consts::TAU / 48_000.0).sin() * 0.5).collect();
//! let chroma = chromagram(&a440, 48_000, &StftOptions::default(), 0.0, 0.0)?;
//! let middle = &chroma.data[(chroma.frames as usize / 2) * 12..][..12];
//! let loudest = middle.iter().enumerate().max_by(|a, b| a.1.total_cmp(b.1)).unwrap().0;
//! assert_eq!(loudest, 9); // pitch class A
//!
//! let tempo = TempoMap::constant(120.0, 4, 0.0)?;
//! assert!((tempo.seconds_at_beat(4.0)? - 2.0).abs() < 1e-9);
//! # Ok::<(), sturdy::audio::AudioError>(())
//! ```

use glam::Vec3;
use sturdy_sys::audio_tools::ffi;

use crate::audio::{Audio, AudioError, Bus, Sound, Voice};
use cxx::UniquePtr;

/// The window of an FFT frame. The numbers match `sturdy_audio_window`'s kinds.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum Window {
    Rectangular = 0,
    #[default]
    Hann = 1,
    Hamming = 2,
    Blackman = 3,
    BlackmanHarris = 4,
    Nuttall = 5,
    FlatTop = 6,
    Kaiser = 7,
    Gaussian = 8,
    Tukey = 9,
    Sine = 10,
}

/// How the short-time Fourier transform cuts the signal up.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct StftOptions {
    pub window_size: u32,
    pub hop: u32,
    /// 0 uses `window_size`; larger zero-pads each frame.
    pub fft_size: u32,
    pub window: Window,
    /// Centre the first frame on sample 0.
    pub center: bool,
}

impl Default for StftOptions {
    fn default() -> Self {
        Self { window_size: 2048, hop: 512, fft_size: 0, window: Window::Hann, center: true }
    }
}

impl StftOptions {
    fn desc(&self) -> ffi::StftDesc {
        ffi::StftDesc { window_size: self.window_size, hop: self.hop, fft_size: self.fft_size, window_type: self.window as u32, center: self.center }
    }
}

/// Per-frame values, frame-major: `data[frame * columns + column]`.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Frames {
    pub frames: u32,
    pub columns: u32,
    pub data: Vec<f32>,
}

impl Frames {
    fn from_ffi(raw: ffi::FramesDesc) -> Self {
        Self { frames: raw.frames, columns: raw.columns, data: raw.data }
    }

    /// One frame's values.
    pub fn frame(&self, index: u32) -> Option<&[f32]> {
        let columns = self.columns as usize;
        self.data.get(index as usize * columns..(index as usize + 1) * columns)
    }
}

/// The mel-scale power spectrogram. `low_hz` and `high_hz` of 0 mean 0 Hz and the Nyquist frequency; `decibels` converts power to decibels.
pub fn mel_spectrogram(samples: &[f32], sample_rate: u32, stft: &StftOptions, bands: u32, low_hz: f32, high_hz: f32, decibels: bool) -> Result<Frames, AudioError> {
    Ok(Frames::from_ffi(ffi::mel_spectrogram(samples, sample_rate, &stft.desc(), bands, low_hz, high_hz, decibels)?))
}

/// Mel-frequency cepstral coefficients per frame: the DCT-II of the log mel spectrogram in decibels.
pub fn mfcc(samples: &[f32], sample_rate: u32, stft: &StftOptions, bands: u32, coefficients: u32) -> Result<Frames, AudioError> {
    Ok(Frames::from_ffi(ffi::mfcc(samples, sample_rate, &stft.desc(), bands, coefficients)?))
}

/// Energy per pitch class (C, C#, ... B) per frame, each frame scaled to a peak of 1. `low_hz` and `high_hz` of 0 mean 55 and 5000 Hz.
pub fn chromagram(samples: &[f32], sample_rate: u32, stft: &StftOptions, low_hz: f32, high_hz: f32) -> Result<Frames, AudioError> {
    Ok(Frames::from_ffi(ffi::chromagram(samples, sample_rate, &stft.desc(), low_hz, high_hz)?))
}

/// One band of an octave-band analysis.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct BandLevel {
    pub center_hz: f32,
    pub low_hz: f32,
    pub high_hz: f32,
    pub level_db: f32,
}

/// Level per 1/`bands_per_octave`-octave band of one magnitude spectrum (`fft_size / 2 + 1` bins).
pub fn octave_bands(magnitudes: &[f32], fft_size: u32, sample_rate: u32, bands_per_octave: u32, low_hz: f32, high_hz: f32) -> Result<Vec<BandLevel>, AudioError> {
    Ok(ffi::octave_bands(magnitudes, fft_size, sample_rate, bands_per_octave, low_hz, high_hz)?
        .into_iter()
        .map(|b| BandLevel { center_hz: b.center_hz, low_hz: b.low_hz, high_hz: b.high_hz, level_db: b.level_db })
        .collect())
}

/// A peak of a magnitude spectrum, its frequency interpolated between bins.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct SpectralPeak {
    pub frequency_hz: f32,
    pub magnitude: f32,
}

pub fn find_spectral_peaks(magnitudes: &[f32], fft_size: u32, sample_rate: u32, max_peaks: u32, min_magnitude: f32) -> Result<Vec<SpectralPeak>, AudioError> {
    Ok(ffi::find_spectral_peaks(magnitudes, fft_size, sample_rate, max_peaks, min_magnitude)?
        .into_iter()
        .map(|p| SpectralPeak { frequency_hz: p.frequency_hz, magnitude: p.magnitude })
        .collect())
}

/// A power spectral density: power per hertz at each frequency.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct PowerSpectrum {
    pub frequencies: Vec<f32>,
    pub density: Vec<f32>,
}

/// Welch's method: the averaged spectrum of overlapping `segment`-sample windows (`overlap` 0 to just under 1).
pub fn welch_psd(samples: &[f32], sample_rate: u32, segment: u32, overlap: f32, window: Window) -> Result<PowerSpectrum, AudioError> {
    let raw = ffi::welch_psd(samples, sample_rate, segment, overlap, window as u32)?;
    Ok(PowerSpectrum { frequencies: raw.frequencies, density: raw.density })
}

/// Autocorrelation up to `max_lag` (below the sample count), optionally normalised so lag 0 is 1.
pub fn autocorrelation(samples: &[f32], max_lag: u64, normalize: bool) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::autocorrelation(samples, max_lag, normalize)?)
}

/// Full cross-correlation (`a.len() + b.len() - 1` values).
pub fn cross_correlation(a: &[f32], b: &[f32]) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::cross_correlation(a, b)?)
}

/// Convolution by FFT (`a.len() + b.len() - 1` values): reverbs, filters, impulse responses.
pub fn fast_convolve(a: &[f32], b: &[f32]) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::fast_convolve(a, b)?)
}

/// The amplitude envelope (magnitude of the analytic signal).
pub fn analytic_envelope(samples: &[f32]) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::analytic_envelope(samples)?)
}

pub fn real_cepstrum(samples: &[f32]) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::real_cepstrum(samples)?)
}

/// The orthonormal DCT-II, and its inverse.
pub fn dct2(samples: &[f32]) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::dct2(samples)?)
}

pub fn idct2(coefficients: &[f32]) -> Result<Vec<f32>, AudioError> {
    Ok(ffi::idct2(coefficients)?)
}

/// One frame of a pitch track.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PitchFrame {
    pub seconds: f64,
    /// 0 when the frame has no clear pitch.
    pub frequency_hz: f32,
    pub confidence: f32,
}

/// YIN pitch over a whole signal, one result per `hop`.
pub fn track_pitch(samples: &[f32], sample_rate: u32, window: u32, hop: u32, min_hz: f32, max_hz: f32, threshold: f32) -> Result<Vec<PitchFrame>, AudioError> {
    Ok(ffi::track_pitch(samples, sample_rate, window, hop, min_hz, max_hz, threshold)?
        .into_iter()
        .map(|f| PitchFrame { seconds: f.seconds, frequency_hz: f.frequency_hz, confidence: f.confidence })
        .collect())
}

/// Hertz to a fractional MIDI note number (A4 = 440 Hz = 69); 0 for a frequency that is not positive.
pub fn frequency_to_midi(hz: f32) -> f32 {
    ffi::frequency_to_midi(hz)
}

pub fn midi_to_frequency(note: f32) -> f32 {
    ffi::midi_to_frequency(note)
}

/// The numbers that describe a window.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct WindowProperties {
    /// The amplitude a windowed sine reads at its bin.
    pub coherent_gain: f32,
    /// The mean of the squares.
    pub power_gain: f32,
    /// The equivalent noise bandwidth, in bins.
    pub noise_bandwidth_bins: f32,
}

pub fn window_properties(window: Window, size: u32, parameter: f32) -> Result<WindowProperties, AudioError> {
    let raw = ffi::window_properties(window as u32, size, parameter)?;
    Ok(WindowProperties { coherent_gain: raw.coherent_gain, power_gain: raw.power_gain, noise_bandwidth_bins: raw.noise_bandwidth_bins })
}

// ---- tempo maps -----------------------------------------------------------------------------------------------------------------------------

/// A tempo (and time signature) from `beat` on.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TempoChange {
    pub beat: f64,
    pub bpm: f64,
    pub beats_per_bar: u32,
}

impl TempoChange {
    fn desc(&self) -> ffi::TempoChangeDesc {
        ffi::TempoChangeDesc { beat: self.beat, bpm: self.bpm, beats_per_bar: self.beats_per_bar }
    }
}

/// Beats and bars over time, with tempo and time-signature changes.
pub struct TempoMap(UniquePtr<ffi::TempoObj>);

unsafe impl Send for TempoMap {}
unsafe impl Sync for TempoMap {}

impl TempoMap {
    /// One steady tempo; beat 0 falls `first_beat_seconds` into the audio.
    pub fn constant(bpm: f64, beats_per_bar: u32, first_beat_seconds: f64) -> Result<Self, AudioError> {
        Ok(Self(ffi::tempo_new_constant(bpm, beats_per_bar, first_beat_seconds)?))
    }

    /// A map of changes with ascending beats, the first at beat 0.
    pub fn new(changes: &[TempoChange], first_beat_seconds: f64) -> Result<Self, AudioError> {
        let raw: Vec<ffi::TempoChangeDesc> = changes.iter().map(TempoChange::desc).collect();
        Ok(Self(ffi::tempo_new(&raw, first_beat_seconds)?))
    }

    pub fn add(&mut self, change: &TempoChange) -> Result<(), AudioError> {
        Ok(ffi::tempo_add(self.0.pin_mut(), &change.desc())?)
    }

    pub fn set_first_beat_seconds(&mut self, seconds: f64) -> Result<(), AudioError> {
        Ok(ffi::tempo_set_first_beat(self.0.pin_mut(), seconds)?)
    }

    fn query(&self, query: u8, value: f64) -> Result<f64, AudioError> {
        Ok(ffi::tempo_query(&self.0, query, value)?)
    }

    pub fn seconds_at_beat(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(0, beat)
    }

    pub fn beat_at_seconds(&self, seconds: f64) -> Result<f64, AudioError> {
        self.query(1, seconds)
    }

    pub fn bpm_at_beat(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(2, beat)
    }

    pub fn beats_per_bar_at(&self, beat: f64) -> Result<u32, AudioError> {
        self.query(3, beat).map(|v| v as u32)
    }

    /// The next beat line after `beat`.
    pub fn next_beat(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(4, beat)
    }

    /// The next bar line after `beat`.
    pub fn next_bar(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(5, beat)
    }

    /// The first beat line at or after `beat`.
    pub fn beat_at_or_after(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(6, beat)
    }

    /// The first bar line at or after `beat`.
    pub fn bar_at_or_after(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(7, beat)
    }

    /// The position of `beat` within its bar (0 on the downbeat).
    pub fn beat_in_bar(&self, beat: f64) -> Result<f64, AudioError> {
        self.query(8, beat)
    }

    /// The bar number (from 0) `beat` falls in.
    pub fn bar_at(&self, beat: f64) -> Result<u32, AudioError> {
        self.query(9, beat).map(|v| v as u32)
    }

    /// The times of every `every_n`-th beat from `first_beat` to `last_beat`: put a marker at each with [`Audio::add_marker`].
    pub fn beat_seconds(&self, first_beat: f64, last_beat: f64, every_n: u32) -> Result<Vec<f64>, AudioError> {
        Ok(ffi::tempo_beat_seconds(&self.0, first_beat, last_beat, every_n)?)
    }
}

// ---- music ----------------------------------------------------------------------------------------------------------------------------------

/// When a transition or a stinger waits for the music's grid.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum Quantize {
    #[default]
    Immediate = 0,
    NextBeat = 1,
    NextBar = 2,
}

/// Where a track's audio comes from.
pub enum TrackSource<'a> {
    /// Streamed from a file as it plays.
    File(&'a str),
    /// A loaded sound.
    Sound(&'a Sound),
}

/// A piece of music.
pub struct MusicTrack<'a> {
    pub source: TrackSource<'a>,
    /// Shown by [`MusicPlayer::current_name`]; empty uses the file's name.
    pub name: String,
    /// Tempo, for quantised transitions; 0 for none.
    pub bpm: f64,
    pub beats_per_bar: u32,
    pub first_beat_seconds: f64,
    pub looping: bool,
    pub volume: f32,
}

impl<'a> MusicTrack<'a> {
    pub fn new(source: TrackSource<'a>) -> Self {
        Self { source, name: String::new(), bpm: 0.0, beats_per_bar: 4, first_beat_seconds: 0.0, looping: true, volume: 1.0 }
    }

    fn desc(&self) -> ffi::TrackDesc {
        ffi::TrackDesc {
            name: self.name.clone(),
            path: match self.source {
                TrackSource::File(path) => path.to_owned(),
                TrackSource::Sound(_) => String::new(),
            },
            bpm: self.bpm,
            beats_per_bar: self.beats_per_bar,
            first_beat_seconds: self.first_beat_seconds,
            looping: self.looping,
            volume: self.volume,
        }
    }
}

/// Plays one piece of music at a time, crossfading between tracks and quantising starts to the beat. Call [`update`](Self::update) every frame. Drop it
/// before the [`Audio`] it was made from.
pub struct MusicPlayer(UniquePtr<ffi::MusicObj>);

unsafe impl Send for MusicPlayer {}

impl MusicPlayer {
    /// A player on `bus` (`None`: the primary output's master).
    pub fn new(audio: &Audio, bus: Option<Bus>) -> Result<Self, AudioError> {
        Ok(Self(ffi::music_new(audio.system(), bus.map_or(0, |b| b.id()))?))
    }

    /// Starts `track`, crossfading from the current one over `crossfade_seconds`, at the time `quantize` says. False when the track could not be opened.
    pub fn play(&mut self, track: &MusicTrack<'_>, crossfade_seconds: f32, quantize: Quantize) -> Result<bool, AudioError> {
        let desc = track.desc();
        Ok(match track.source {
            TrackSource::File(_) => ffi::music_play_path(self.0.pin_mut(), &desc, crossfade_seconds, quantize as u8)?,
            TrackSource::Sound(sound) => ffi::music_play_sound(self.0.pin_mut(), &desc, &sound.0, crossfade_seconds, quantize as u8)?,
        })
    }

    /// Plays `track` when the current one ends.
    pub fn queue(&mut self, track: &MusicTrack<'_>, crossfade_seconds: f32) -> Result<(), AudioError> {
        let desc = track.desc();
        Ok(match track.source {
            TrackSource::File(_) => ffi::music_queue_path(self.0.pin_mut(), &desc, crossfade_seconds)?,
            TrackSource::Sound(sound) => ffi::music_queue_sound(self.0.pin_mut(), &desc, &sound.0, crossfade_seconds)?,
        })
    }

    pub fn stop(&mut self, fade_seconds: f32) {
        ffi::music_stop(self.0.pin_mut(), fade_seconds);
    }

    pub fn pause(&mut self) {
        ffi::music_pause(self.0.pin_mut());
    }

    pub fn resume(&mut self) {
        ffi::music_resume(self.0.pin_mut());
    }

    pub fn set_volume(&mut self, volume: f32, fade_seconds: f32) {
        ffi::music_set_volume(self.0.pin_mut(), volume, fade_seconds);
    }

    /// A one-shot laid over the music on the grid; its voice, if it could start.
    pub fn play_stinger(&mut self, stinger: &Sound, quantize: Quantize, volume: f32) -> Option<Voice> {
        let voice = ffi::music_play_stinger(self.0.pin_mut(), &stinger.0, quantize as u8, volume);
        (voice != 0).then_some(Voice(voice))
    }

    /// Drives crossfades, queued tracks and scheduled starts.
    pub fn update(&mut self) {
        ffi::music_update(self.0.pin_mut());
    }

    pub fn playing(&self) -> bool {
        ffi::music_playing(&self.0)
    }

    pub fn current_name(&self) -> String {
        ffi::music_current_name(&self.0)
    }

    /// The current track's voice.
    pub fn current_voice(&self) -> Option<Voice> {
        let voice = ffi::music_current_voice(&self.0);
        (voice != 0).then_some(Voice(voice))
    }

    /// The current track's position in beats.
    pub fn beat_position(&self) -> f64 {
        ffi::music_beat_position(&self.0)
    }

    /// Seconds until the grid point `quantize` names.
    pub fn seconds_to_next(&self, quantize: Quantize) -> f64 {
        ffi::music_seconds_to_next(&self.0, quantize as u8)
    }
}

// ---- cues -----------------------------------------------------------------------------------------------------------------------------------

/// How a cue picks which of its variations to play.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum CueSelection {
    Random = 0,
    /// Weighted random, never the same twice in a row.
    #[default]
    RandomNoRepeat = 1,
    RoundRobin = 2,
    /// All of them at once (a gunshot: crack, body and tail).
    Layered = 3,
}

/// What happens to a request beyond `max_instances`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u8)]
pub enum CueLimit {
    RejectNew = 0,
    #[default]
    StopOldest = 1,
}

/// How a cue varies and limits itself.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct CueOptions {
    pub selection: CueSelection,
    pub volume: f32,
    /// A random +-fraction of volume per play.
    pub volume_variation: f32,
    pub pitch: f32,
    /// A random +-semitones per play.
    pub pitch_variation_semitones: f32,
    /// 0 for no limit.
    pub max_instances: u32,
    pub limit: CueLimit,
    /// Requests closer together than this are ignored.
    pub cooldown_seconds: f32,
    /// Placed in the world (true) or heard as recorded (false).
    pub spatial: bool,
}

impl Default for CueOptions {
    fn default() -> Self {
        Self {
            selection: CueSelection::RandomNoRepeat,
            volume: 1.0,
            volume_variation: 0.0,
            pitch: 1.0,
            pitch_variation_semitones: 0.0,
            max_instances: 0,
            limit: CueLimit::StopOldest,
            cooldown_seconds: 0.0,
            spatial: true,
        }
    }
}

/// A sound effect with variations.
pub struct Cue(UniquePtr<ffi::CueObj>);

unsafe impl Send for Cue {}
unsafe impl Sync for Cue {}

impl Cue {
    pub fn new(name: &str, options: &CueOptions) -> Result<Self, AudioError> {
        Ok(Self(ffi::cue_new(
            name,
            &ffi::CueDesc {
                selection: options.selection as u8,
                volume: options.volume,
                volume_variation: options.volume_variation,
                pitch: options.pitch,
                pitch_variation_semitones: options.pitch_variation_semitones,
                max_instances: options.max_instances,
                limit: options.limit as u8,
                cooldown_seconds: options.cooldown_seconds,
                spatial: options.spatial,
            },
        )?))
    }

    /// Adds a variation: `weight` (positive) for random choice, `volume` a gain of its own. The cue keeps the sound alive.
    pub fn add_variation(&mut self, sound: &Sound, weight: f32, volume: f32) -> Result<(), AudioError> {
        Ok(ffi::cue_add_variation(self.0.pin_mut(), &sound.0, weight, volume)?)
    }
}

/// The scaling and placement of one play of a cue.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct CuePlay {
    pub volume: f32,
    pub pitch: f32,
    pub position: Vec3,
    pub delay_seconds: f32,
    /// `None` routes to the primary master.
    pub bus: Option<Bus>,
}

impl Default for CuePlay {
    fn default() -> Self {
        Self { volume: 1.0, pitch: 1.0, position: Vec3::ZERO, delay_seconds: 0.0, bus: None }
    }
}

/// Plays cues on one audio system. Drop it before the [`Audio`] it was made from; cues must outlive the plays they started only in the sense that a cue
/// must not move while a player counts its instances (it does not: a [`Cue`] is boxed).
pub struct CuePlayer(UniquePtr<ffi::CuePlayerObj>);

unsafe impl Send for CuePlayer {}

impl CuePlayer {
    /// `seed` 0 is 1.
    pub fn new(audio: &Audio, seed: u64) -> Result<Self, AudioError> {
        Ok(Self(ffi::cue_player_new(audio.system(), seed)?))
    }

    /// Plays the cue; the first voice started, or `None` when the cue refused (empty, cooling down or at its limit). `now_seconds` is any steady clock
    /// ([`Audio::clock_seconds`] will do), for the cooldown.
    pub fn play(&mut self, cue: &Cue, now_seconds: f64, play: &CuePlay) -> Result<Option<Voice>, AudioError> {
        let voice = ffi::cue_play(self.0.pin_mut(), &cue.0, now_seconds, play.volume, play.pitch, play.position.to_array(), play.delay_seconds, play.bus.map_or(u32::MAX, |b| b.id()))?;
        Ok((voice != 0).then_some(Voice(voice)))
    }

    pub fn active_instances(&mut self, cue: &Cue) -> u32 {
        ffi::cue_active_instances(self.0.pin_mut(), &cue.0)
    }

    pub fn stop_all(&mut self, cue: &Cue, fade_seconds: f32) {
        ffi::cue_stop_all(self.0.pin_mut(), &cue.0, fade_seconds);
    }
}

// ---- images ---------------------------------------------------------------------------------------------------------------------------------

/// An RGBA image, `width * height * 4` bytes, top row first.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Image {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<u8>,
}

impl Image {
    fn from_ffi(raw: ffi::ImageDesc) -> Self {
        Self { width: raw.width, height: raw.height, rgba: raw.rgba }
    }

    /// Writes the image to a PNG file.
    pub fn write_png(&self, path: impl AsRef<std::path::Path>) -> Result<(), AudioError> {
        Ok(ffi::write_png(&path.as_ref().to_string_lossy(), &self.rgba, self.width, self.height)?)
    }
}

/// The waveform of a sound's frames `start_frame..end_frame` (`0..0`: all). Colours are `0xRRGGBBAA`; 0 keeps the default. `stacked` gives each channel
/// its own lane, otherwise they fold into one.
pub fn render_waveform(sound: &Sound, frames: std::ops::Range<u64>, width: u32, height: u32, background: u32, wave: u32, stacked: bool) -> Result<Image, AudioError> {
    Ok(Image::from_ffi(ffi::render_waveform(&sound.0, frames.start, frames.end, width, height, background, wave, stacked)?))
}

/// How a spectrogram's frequency axis runs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum FrequencyScale {
    Linear = 0,
    Log = 1,
    Mel = 2,
}

/// How a spectrogram is coloured.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum ColorMap {
    Gray = 0,
    Viridis = 1,
    Magma = 2,
    Inferno = 3,
    Heat = 4,
    Ice = 5,
}

/// A spectrogram of a sound's frames as an image; `db_floor` and `db_ceiling` set the range of colours.
#[allow(clippy::too_many_arguments)]
pub fn render_spectrogram(sound: &Sound, frames: std::ops::Range<u64>, width: u32, height: u32, scale: FrequencyScale, map: ColorMap, db_floor: f32, db_ceiling: f32) -> Result<Image, AudioError> {
    Ok(Image::from_ffi(ffi::render_spectrogram(&sound.0, frames.start, frames.end, width, height, scale as u32, map as u32, db_floor, db_ceiling)?))
}

/// An oscilloscope trace of mono samples; `trigger` starts the trace on a rising zero crossing so a steady tone holds still.
pub fn render_oscilloscope(samples: &[f32], width: u32, height: u32, trace: u32, background: u32, trigger: bool) -> Result<Image, AudioError> {
    Ok(Image::from_ffi(ffi::render_oscilloscope(samples, width, height, trace, background, trigger)?))
}

/// A goniometer (stereo phase scope), `size` pixels square, from matching left and right samples.
pub fn render_goniometer(left: &[f32], right: &[f32], size: u32, trace: u32, background: u32) -> Result<Image, AudioError> {
    Ok(Image::from_ffi(ffi::render_goniometer(left, right, size, trace, background)?))
}

/// Vertical bars for values in 0..1 (a spectrum display).
pub fn render_bars(values: &[f32], width: u32, height: u32, bar: u32, background: u32, gap: u32) -> Result<Image, AudioError> {
    Ok(Image::from_ffi(ffi::render_bars(values, width, height, bar, background, gap)?))
}

/// Correlation of two channels: 1 for identical, 0 for unrelated, -1 for inverted.
pub fn stereo_correlation(left: &[f32], right: &[f32]) -> Result<f32, AudioError> {
    Ok(ffi::stereo_correlation(left, right)?)
}
