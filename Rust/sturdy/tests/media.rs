//! `sturdy::media` against the statically bundled engine, headless: probing, editing, encoding round trips, loudness, waveform peaks and RTP over loopback.

use std::f32::consts::PI;
use sturdy::audio::Sound;
use sturdy::media::{self, EditOp, EncodeOptions, Format, LoudnessMeter, RtpCodec, RtpReceiver, RtpSender, RtpStream};

fn sine(hz: f32, amplitude: f32, rate: u32, frames: usize) -> Vec<f32> {
    (0..frames).map(|i| amplitude * (2.0 * PI * hz * i as f32 / rate as f32).sin()).collect()
}

fn temp(name: &str) -> std::path::PathBuf {
    std::env::temp_dir().join(format!("sturdy_media_test_{}_{name}", std::process::id()))
}

#[test]
fn formats_and_probe() {
    assert!(media::formats().contains("FLAC"));
    let sound = Sound::from_pcm(1, 48000, &sine(1000.0, 0.5, 48000, 48000)).unwrap();
    let path = temp("probe.wav");
    sound.save(&path, &EncodeOptions::default()).unwrap();
    let json = media::probe(&path).unwrap();
    assert!(json.contains("48000"), "{json}");
    assert!(media::probe(temp("missing.wav")).is_err());
    let _ = std::fs::remove_file(path);
}

#[test]
fn encode_round_trips_and_transcode() {
    let sound = Sound::from_pcm(2, 44100, &(0..44100).flat_map(|i| {
        let v = 0.4 * (2.0 * PI * 440.0 * i as f32 / 44100.0).sin();
        [v, -v]
    }).collect::<Vec<_>>()).unwrap();
    for (format, name) in [(Format::Flac, "a.flac"), (Format::Alac, "a.m4a"), (Format::Wav, "a.wav")] {
        let path = temp(name);
        sound.save(&path, &EncodeOptions { format, ..EncodeOptions::default() }).unwrap();
        let back = Sound::load(&path).unwrap();
        assert_eq!((back.channels(), back.sample_rate(), back.frames()), (2, 44100, 44100), "{name}");
        let a = sound.read(1000, 100);
        let b = back.read(1000, 100);
        let worst = a.iter().zip(&b).map(|(x, y)| (x - y).abs()).fold(0.0f32, f32::max);
        assert!(worst < 1e-3, "{name} differs by {worst}");
        let _ = std::fs::remove_file(path);
    }
    let from = temp("t_in.wav");
    let to = temp("t_out.flac");
    sound.save(&from, &EncodeOptions::default()).unwrap();
    media::transcode(&from, &to, &EncodeOptions { format: Format::Flac, channels: 1, ..EncodeOptions::default() }).unwrap();
    assert_eq!(Sound::load(&to).unwrap().channels(), 1);
    let _ = std::fs::remove_file(from);
    let _ = std::fs::remove_file(to);
}

#[test]
fn streaming_encoder() {
    let path = temp("enc.wav");
    let enc = media::Encoder::open(&path, 1, 48000, &EncodeOptions::default()).unwrap();
    let tone = sine(500.0, 0.3, 48000, 4800);
    enc.write(&tone).unwrap();
    enc.write(&tone).unwrap();
    enc.finish().unwrap();
    assert!(enc.write(&tone).is_err());
    assert_eq!(Sound::load(&path).unwrap().frames(), 9600);
    let _ = std::fs::remove_file(path);
}

#[test]
fn editing_loudness_and_peaks() {
    let rate = 48000;
    let sound = Sound::from_pcm(1, rate, &sine(1000.0, 0.1, rate, rate as usize * 2)).unwrap();
    let before = sound.loudness();
    assert!((before.integrated + 23.0).abs() < 0.5, "{before:?}");
    let louder = sound.edit(EditOp::NormalizeLufs, -16.0, 0.0).unwrap();
    assert!((louder.loudness().integrated + 16.0).abs() < 0.5);
    let sliced = sound.edit(EditOp::Slice, 0.5, 1.0).unwrap();
    assert_eq!(sliced.frames(), 24000);
    // A reversed range keeps nothing: either an error or an empty sound, never garbage.
    assert!(sound.edit(EditOp::Slice, 1.0, 0.5).map_or(true, |s| s.frames() == 0));
    let doubled = sound.concat(&sound, 0.0).unwrap();
    assert_eq!(doubled.frames(), sound.frames() * 2);
    let mixed = sound.mix(&sound, 0.0, 1.0, 1.0).unwrap();
    let peak = mixed.read(0, 4800).iter().fold(0.0f32, |m, v| m.max(v.abs()));
    assert!((peak - 0.2).abs() < 0.01, "{peak}");
    let peaks = sound.peaks(0, 48000, 10, None).unwrap();
    assert_eq!(peaks.len(), 10);
    assert!(peaks.iter().all(|p| (p.max - 0.1).abs() < 0.01 && (p.min + 0.1).abs() < 0.01));
    assert!(sound.peaks(0, 48000, 10, Some(5)).is_err());

    let meter = LoudnessMeter::new(1, rate).unwrap();
    meter.process(&sine(1000.0, 0.1, rate, rate as usize * 2));
    assert!((meter.result().integrated + 23.0).abs() < 0.5);
    meter.reset();
    assert!(LoudnessMeter::new(0, rate).is_err());
}

#[test]
fn noise_reduction_lowers_a_noise_floor() {
    let rate = 48000u32;
    let mut state = 12345u64;
    let mut noise = || {
        state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        ((state >> 40) as f32 / (1u64 << 24) as f32) * 2.0 - 1.0
    };
    let samples: Vec<f32> = (0..rate as usize * 2).map(|_| 0.05 * noise()).collect();
    let sound = Sound::from_pcm(1, rate, &samples).unwrap();
    let cleaned = sound.reduce_noise(Some((0.0, 0.5)), 20.0).unwrap();
    let rms = |s: &Sound| {
        let d = s.read(rate as u64 / 2, rate as u64);
        (d.iter().map(|v| v * v).sum::<f32>() / d.len() as f32).sqrt()
    };
    assert!(rms(&cleaned) < rms(&sound) * 0.5, "{} vs {}", rms(&cleaned), rms(&sound));
}

#[test]
fn rtp_loopback() {
    let stream = RtpStream { codec: RtpCodec::Pcm16, sample_rate: 48000, channels: 1, ..RtpStream::default() };
    let receiver = RtpReceiver::new("127.0.0.1", 0, "", &stream, 48000, 0.0, -1.0).unwrap();
    let port = receiver.port();
    assert_ne!(port, 0);
    let sender = RtpSender::new("127.0.0.1", port, &stream, 0, false).unwrap();
    assert!(sender.sdp().contains("m=audio"));
    let tone = sine(1000.0, 0.3, 48000, 48000);
    for chunk in tone.chunks(960) {
        assert!(sender.write(chunk));
    }
    sender.flush();
    let mut waited = 0;
    while receiver.stats().packets < 50 && waited < 100 {
        std::thread::sleep(std::time::Duration::from_millis(20));
        waited += 1;
    }
    assert!(receiver.stats().packets >= 50, "{:?}", receiver.stats());
    assert!(sender.stats().packets >= 50);
    let _stream = receiver.stream();
    assert!(RtpSender::new("", 5004, &stream, 0, false).is_err());
}
