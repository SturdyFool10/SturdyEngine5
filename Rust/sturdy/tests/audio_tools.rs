//! `sturdy::audio_tools`: analysis, tempo maps, music, cues and images. Headless (no device, no window, no GPU).

use glam::{Quat, Vec3};
use sturdy::audio::{Audio, OutputLayout, Sound};
use sturdy::audio_tools::*;

const RATE: u32 = 48_000;

fn sine(hz: f32, seconds: f32) -> Vec<f32> {
    (0..(RATE as f32 * seconds) as usize).map(|i| 0.5 * (i as f32 * hz * std::f32::consts::TAU / RATE as f32).sin()).collect()
}

fn stereo_sound(seconds: f32) -> Sound {
    let mono = sine(440.0, seconds);
    let pcm: Vec<f32> = mono.iter().flat_map(|s| [*s, *s]).collect();
    Sound::from_pcm(2, RATE, &pcm).expect("sound")
}

fn run(audio: &Audio, blocks: usize) {
    let mut block = vec![0.0f32; 256 * 2];
    for _ in 0..blocks {
        audio.update(0.005, Vec3::ZERO, Quat::IDENTITY);
        audio.pull(&mut block, 256);
    }
}

#[test]
fn analysis_finds_the_tone() {
    let a440 = sine(440.0, 1.0);
    let options = StftOptions::default();

    let mel = mel_spectrogram(&a440, RATE, &options, 40, 0.0, 0.0, true).unwrap();
    assert_eq!(mel.columns, 40);
    assert!(mel.frames > 50 && mel.frame(0).is_some() && mel.frame(mel.frames).is_none());
    assert!(mel_spectrogram(&a440, RATE, &options, 0, 0.0, 0.0, true).is_err(), "zero bands");
    assert!(mfcc(&a440, RATE, &options, 40, 13).unwrap().columns == 13);

    let chroma = chromagram(&a440, RATE, &options, 0.0, 0.0).unwrap();
    let middle = chroma.frame(chroma.frames / 2).unwrap();
    let loudest = middle.iter().enumerate().max_by(|a, b| a.1.total_cmp(b.1)).unwrap().0;
    assert_eq!(loudest, 9, "an A is heard as pitch class A");

    let psd = welch_psd(&a440, RATE, 4096, 0.5, Window::Hann).unwrap();
    let peak = psd.density.iter().enumerate().max_by(|a, b| a.1.total_cmp(b.1)).unwrap().0;
    assert!((psd.frequencies[peak] - 440.0).abs() < 15.0);

    let pitch = track_pitch(&a440, RATE, 2048, 2048, 50.0, 1500.0, 0.15).unwrap();
    assert!((pitch[pitch.len() / 2].frequency_hz - 440.0).abs() < 5.0);

    let ac = autocorrelation(&a440[..4800], 999, true).unwrap();
    assert!((ac[0] - 1.0).abs() < 1e-3);
    assert!(autocorrelation(&a440[..100], 500, true).is_err(), "a lag beyond the signal");
    let identity = fast_convolve(&a440[..4800], &[1.0]).unwrap();
    assert!((identity[100] - a440[100]).abs() < 1e-3);
    assert_eq!(cross_correlation(&a440[..4800], &a440[..4800]).unwrap().len(), 9599);
    let envelope = analytic_envelope(&a440[..4800]).unwrap();
    assert!((envelope[2400] - 0.5).abs() < 0.05);
    let round = idct2(&dct2(&a440[..4800]).unwrap()).unwrap();
    assert!((round[1234] - a440[1234]).abs() < 1e-3);
    assert_eq!(real_cepstrum(&a440[..4800]).unwrap().len(), 4800);

    assert!((frequency_to_midi(440.0) - 69.0).abs() < 1e-3);
    assert!((midi_to_frequency(60.0) - 261.6256).abs() < 0.01);
    let hann = window_properties(Window::Hann, 1024, 0.0).unwrap();
    assert!((hann.coherent_gain - 0.5).abs() < 0.01 && (hann.noise_bandwidth_bins - 1.5).abs() < 0.05);
}

#[test]
fn spectral_peaks_and_bands_read_one_spectrum() {
    let a440 = sine(440.0, 1.0);
    let raw = sturdy::acoustics::analysis::spectrogram(&a440, RATE, &Default::default()).unwrap();
    let bins = raw.bins as usize;
    let middle = &raw.data[(raw.frames as usize / 2) * bins..][..bins];
    let fft_size = (bins as u32 - 1) * 2;
    let peaks = find_spectral_peaks(middle, fft_size, RATE, 4, 0.05).unwrap();
    assert!(!peaks.is_empty() && (peaks[0].frequency_hz - 440.0).abs() < 25.0);
    assert!(octave_bands(middle, fft_size, RATE, 3, 25.0, 20_000.0).unwrap().len() > 10);
    assert!(find_spectral_peaks(&middle[..10], fft_size, RATE, 4, 0.05).is_err(), "the bins must match the FFT size");
}

#[test]
fn tempo_maps_count_beats_and_bars() {
    let mut tempo = TempoMap::constant(120.0, 4, 0.5).unwrap();
    assert!((tempo.seconds_at_beat(4.0).unwrap() - 2.5).abs() < 1e-9);
    assert!((tempo.beat_at_seconds(2.5).unwrap() - 4.0).abs() < 1e-9);
    assert!((tempo.next_bar(1.0).unwrap() - 4.0).abs() < 1e-9);
    assert!((tempo.beat_in_bar(5.0).unwrap() - 1.0).abs() < 1e-9 && tempo.bar_at(9.0).unwrap() == 2);
    tempo.add(&TempoChange { beat: 16.0, bpm: 180.0, beats_per_bar: 3 }).unwrap();
    assert!((tempo.bpm_at_beat(20.0).unwrap() - 180.0).abs() < 1e-9 && tempo.beats_per_bar_at(20.0).unwrap() == 3);
    assert_eq!(tempo.beat_seconds(0.0, 8.0, 2).unwrap().len(), 5);
    assert!(TempoMap::constant(0.0, 4, 0.0).is_err());
    assert!(TempoMap::new(&[TempoChange { beat: 0.0, bpm: 120.0, beats_per_bar: 4 }, TempoChange { beat: 0.0, bpm: 90.0, beats_per_bar: 4 }], 0.0).is_err(), "changes must ascend");
    assert!(tempo.beat_seconds(4.0, 2.0, 1).is_err());
}

#[test]
fn music_plays_and_a_cue_respects_its_limit() {
    let audio = Audio::headless(OutputLayout::Stereo, RATE, 256).expect("engine");
    let sound = stereo_sound(2.0);

    let mut music = MusicPlayer::new(&audio, None).unwrap();
    let mut track = MusicTrack::new(TrackSource::Sound(&sound));
    track.name = "theme".into();
    track.bpm = 120.0;
    assert!(music.play(&track, 0.0, Quantize::Immediate).unwrap());
    for _ in 0..20 {
        run(&audio, 1);
        music.update();
    }
    assert!(music.playing());
    assert_eq!(music.current_name(), "theme");
    assert!(music.beat_position() > 0.0);
    assert!(music.current_voice().is_some());
    music.stop(0.0);

    let mut cue = Cue::new("step", &CueOptions { selection: CueSelection::RoundRobin, max_instances: 1, limit: CueLimit::RejectNew, spatial: false, ..Default::default() }).unwrap();
    let mut player = CuePlayer::new(&audio, 7).unwrap();
    assert!(player.play(&cue, 0.0, &CuePlay::default()).unwrap().is_none(), "a cue with no variations plays nothing");
    cue.add_variation(&sound, 1.0, 1.0).unwrap();
    assert!(cue.add_variation(&sound, 0.0, 1.0).is_err(), "a zero weight");
    assert!(player.play(&cue, 0.0, &CuePlay::default()).unwrap().is_some());
    assert_eq!(player.active_instances(&cue), 1);
    assert!(player.play(&cue, 0.5, &CuePlay::default()).unwrap().is_none(), "at the limit");
    player.stop_all(&cue, 0.0);
}

#[test]
fn images_are_drawn_and_written() {
    let sound = stereo_sound(1.0);
    let wave = render_waveform(&sound, 0..0, 64, 32, 0, 0, true).unwrap();
    assert_eq!((wave.width, wave.height, wave.rgba.len()), (64, 32, 64 * 32 * 4));
    assert!(wave.rgba.chunks(4).any(|p| p != &wave.rgba[..4]), "not one flat colour");
    assert!(render_waveform(&sound, 100..50, 64, 32, 0, 0, true).is_err(), "an inverted range");
    assert!(render_waveform(&sound, 0..0, 0, 32, 0, 0, true).is_err(), "a zero width");
    render_spectrogram(&sound, 0..0, 64, 32, FrequencyScale::Log, ColorMap::Magma, -90.0, 0.0).unwrap();

    let tone = sine(440.0, 0.1);
    render_oscilloscope(&tone, 64, 32, 0, 0, true).unwrap();
    render_goniometer(&tone, &tone, 32, 0, 0).unwrap();
    let bars = render_bars(&[0.1, 0.5, 0.9, 0.3], 64, 32, 0, 0, 1).unwrap();
    assert!((stereo_correlation(&tone, &tone).unwrap() - 1.0).abs() < 1e-3);

    let path = std::env::temp_dir().join("sturdy_rs_audio_tools_test.png");
    bars.write_png(&path).unwrap();
    assert!(std::fs::metadata(&path).unwrap().len() > 50);
    std::fs::remove_file(&path).ok();
}
