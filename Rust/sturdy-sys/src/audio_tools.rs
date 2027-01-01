//! Raw `cxx` bindings for the audio package's offline and music tools: signal analysis beyond the basics, tempo maps, a music player, sound cues and
//! waveform images. Safe wrappers live in `sturdy::audio_tools`.

#[cxx::bridge(namespace = "sturdy_rs::audio_tools")]
pub mod ffi {
    /// `SFT::Audio::StftSettings`.
    #[derive(Debug, Clone, Copy, PartialEq)]
    struct StftDesc {
        window_size: u32,
        hop: u32,
        /// 0: `window_size`.
        fft_size: u32,
        /// 0 rectangular, 1 Hann, 2 Hamming, 3 Blackman, 4 Blackman-Harris, 5 Nuttall, 6 flat top, 7 Kaiser, 8 Gaussian, 9 Tukey, 10 sine.
        window_type: u32,
        center: bool,
    }

    /// Frames of per-frame values, frame-major.
    #[derive(Debug, Clone, Default)]
    struct FramesDesc {
        frames: u32,
        columns: u32,
        data: Vec<f32>,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct BandDesc {
        center_hz: f32,
        low_hz: f32,
        high_hz: f32,
        level_db: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct PeakDesc {
        frequency_hz: f32,
        magnitude: f32,
    }

    #[derive(Debug, Clone, Default)]
    struct PsdDesc {
        frequencies: Vec<f32>,
        density: Vec<f32>,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct PitchDesc {
        seconds: f64,
        frequency_hz: f32,
        confidence: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct WindowPropsDesc {
        coherent_gain: f32,
        power_gain: f32,
        noise_bandwidth_bins: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct TempoChangeDesc {
        beat: f64,
        bpm: f64,
        beats_per_bar: u32,
    }

    /// A piece of music; `path` is empty when a sound is given instead.
    #[derive(Debug, Clone, PartialEq)]
    struct TrackDesc {
        name: String,
        path: String,
        bpm: f64,
        beats_per_bar: u32,
        first_beat_seconds: f64,
        looping: bool,
        volume: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct CueDesc {
        /// 0 random, 1 random without repeats, 2 round robin, 3 layered.
        selection: u8,
        volume: f32,
        volume_variation: f32,
        pitch: f32,
        pitch_variation_semitones: f32,
        max_instances: u32,
        /// 0 reject new, 1 stop the oldest.
        limit: u8,
        cooldown_seconds: f32,
        spatial: bool,
    }

    #[derive(Debug, Clone, Default)]
    struct ImageDesc {
        width: u32,
        height: u32,
        /// `width * height * 4` bytes, top row first.
        rgba: Vec<u8>,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/audio_tools.hpp");
        include!("sturdy_rs/audio.hpp");

        #[namespace = "sturdy_rs::audio"]
        type SystemBox = crate::audio::ffi::SystemBox;
        #[namespace = "sturdy_rs::audio"]
        type SoundObj = crate::audio::ffi::SoundObj;

        type TempoObj;
        type MusicObj;
        type CueObj;
        type CuePlayerObj;

        // ---- analysis (mono samples) ----
        fn mel_spectrogram(samples: &[f32], sample_rate: u32, stft: &StftDesc, bands: u32, low_hz: f32, high_hz: f32, decibels: bool) -> Result<FramesDesc>;
        fn mfcc(samples: &[f32], sample_rate: u32, stft: &StftDesc, bands: u32, coefficients: u32) -> Result<FramesDesc>;
        fn chromagram(samples: &[f32], sample_rate: u32, stft: &StftDesc, low_hz: f32, high_hz: f32) -> Result<FramesDesc>;
        fn octave_bands(magnitudes: &[f32], fft_size: u32, sample_rate: u32, bands_per_octave: u32, low_hz: f32, high_hz: f32) -> Result<Vec<BandDesc>>;
        fn find_spectral_peaks(magnitudes: &[f32], fft_size: u32, sample_rate: u32, max_peaks: u32, min_magnitude: f32) -> Result<Vec<PeakDesc>>;
        fn welch_psd(samples: &[f32], sample_rate: u32, segment: u32, overlap: f32, window_type: u32) -> Result<PsdDesc>;
        fn autocorrelation(samples: &[f32], max_lag: u64, normalize: bool) -> Result<Vec<f32>>;
        fn cross_correlation(a: &[f32], b: &[f32]) -> Result<Vec<f32>>;
        fn fast_convolve(a: &[f32], b: &[f32]) -> Result<Vec<f32>>;
        fn analytic_envelope(samples: &[f32]) -> Result<Vec<f32>>;
        fn real_cepstrum(samples: &[f32]) -> Result<Vec<f32>>;
        fn dct2(samples: &[f32]) -> Result<Vec<f32>>;
        fn idct2(coefficients: &[f32]) -> Result<Vec<f32>>;
        #[allow(clippy::too_many_arguments)]
        fn track_pitch(samples: &[f32], sample_rate: u32, window: u32, hop: u32, min_hz: f32, max_hz: f32, threshold: f32) -> Result<Vec<PitchDesc>>;
        fn frequency_to_midi(hz: f32) -> f32;
        fn midi_to_frequency(note: f32) -> f32;
        fn window_properties(window_type: u32, size: u32, parameter: f32) -> Result<WindowPropsDesc>;

        // ---- tempo maps ----
        fn tempo_new_constant(bpm: f64, beats_per_bar: u32, first_beat_seconds: f64) -> Result<UniquePtr<TempoObj>>;
        fn tempo_new(changes: &[TempoChangeDesc], first_beat_seconds: f64) -> Result<UniquePtr<TempoObj>>;
        fn tempo_add(tempo: Pin<&mut TempoObj>, change: &TempoChangeDesc) -> Result<()>;
        fn tempo_set_first_beat(tempo: Pin<&mut TempoObj>, seconds: f64) -> Result<()>;
        /// `query`: 0 seconds at beat, 1 beat at seconds, 2 bpm at beat, 3 beats per bar at beat, 4 next beat, 5 next bar, 6 beat at or after, 7 bar at or after,
        /// 8 beat in bar, 9 bar number at beat.
        fn tempo_query(tempo: &TempoObj, query: u8, value: f64) -> Result<f64>;
        /// The times of every `every_n`-th beat from `first_beat` to `last_beat`.
        fn tempo_beat_seconds(tempo: &TempoObj, first_beat: f64, last_beat: f64, every_n: u32) -> Result<Vec<f64>>;

        // ---- music ----
        fn music_new(system: &SystemBox, bus: u32) -> Result<UniquePtr<MusicObj>>;
        fn music_play_path(music: Pin<&mut MusicObj>, track: &TrackDesc, crossfade_seconds: f32, quantize: u8) -> Result<bool>;
        fn music_play_sound(music: Pin<&mut MusicObj>, track: &TrackDesc, sound: &SoundObj, crossfade_seconds: f32, quantize: u8) -> Result<bool>;
        fn music_queue_path(music: Pin<&mut MusicObj>, track: &TrackDesc, crossfade_seconds: f32) -> Result<()>;
        fn music_queue_sound(music: Pin<&mut MusicObj>, track: &TrackDesc, sound: &SoundObj, crossfade_seconds: f32) -> Result<()>;
        fn music_stop(music: Pin<&mut MusicObj>, fade_seconds: f32);
        fn music_pause(music: Pin<&mut MusicObj>);
        fn music_resume(music: Pin<&mut MusicObj>);
        fn music_set_volume(music: Pin<&mut MusicObj>, volume: f32, fade_seconds: f32);
        /// The stinger's voice, 0 when it could not start.
        fn music_play_stinger(music: Pin<&mut MusicObj>, stinger: &SoundObj, quantize: u8, volume: f32) -> u64;
        fn music_update(music: Pin<&mut MusicObj>);
        fn music_playing(music: &MusicObj) -> bool;
        fn music_current_name(music: &MusicObj) -> String;
        /// The current track's voice, 0 when nothing plays.
        fn music_current_voice(music: &MusicObj) -> u64;
        fn music_beat_position(music: &MusicObj) -> f64;
        fn music_seconds_to_next(music: &MusicObj, quantize: u8) -> f64;

        // ---- cues ----
        fn cue_new(name: &str, options: &CueDesc) -> Result<UniquePtr<CueObj>>;
        fn cue_add_variation(cue: Pin<&mut CueObj>, sound: &SoundObj, weight: f32, volume: f32) -> Result<()>;
        fn cue_player_new(system: &SystemBox, seed: u64) -> Result<UniquePtr<CuePlayerObj>>;
        /// The first voice started, 0 when the cue refused (empty, cooling down or at its limit). `bus` of `u32::MAX` routes to the master.
        #[allow(clippy::too_many_arguments)]
        fn cue_play(player: Pin<&mut CuePlayerObj>, cue: &CueObj, now_seconds: f64, volume: f32, pitch: f32, position: [f32; 3], delay_seconds: f32, bus: u32) -> Result<u64>;
        fn cue_active_instances(player: Pin<&mut CuePlayerObj>, cue: &CueObj) -> u32;
        fn cue_stop_all(player: Pin<&mut CuePlayerObj>, cue: &CueObj, fade_seconds: f32);

        // ---- images ----
        #[allow(clippy::too_many_arguments)]
        fn render_waveform(sound: &SoundObj, start_frame: u64, end_frame: u64, width: u32, height: u32, background: u32, wave: u32, stacked: bool) -> Result<ImageDesc>;
        #[allow(clippy::too_many_arguments)]
        fn render_spectrogram(sound: &SoundObj, start_frame: u64, end_frame: u64, width: u32, height: u32, scale: u32, color_map: u32, db_floor: f32, db_ceiling: f32) -> Result<ImageDesc>;
        fn render_oscilloscope(samples: &[f32], width: u32, height: u32, trace: u32, background: u32, trigger: bool) -> Result<ImageDesc>;
        fn render_goniometer(left: &[f32], right: &[f32], size: u32, trace: u32, background: u32) -> Result<ImageDesc>;
        fn render_bars(values: &[f32], width: u32, height: u32, bar: u32, background: u32, gap: u32) -> Result<ImageDesc>;
        fn stereo_correlation(left: &[f32], right: &[f32]) -> Result<f32>;
        fn write_png(path: &str, rgba: &[u8], width: u32, height: u32) -> Result<()>;
    }
}
