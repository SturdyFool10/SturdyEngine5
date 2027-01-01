//! Voice markers, loops, events and the engine-level mixing controls of `sturdy::audio`, headless (no device, no window).

use glam::{Quat, Vec3};
use sturdy::audio::{Audio, Marker, MarkerAction, OutputLayout, PlayOptions, Sound, VoiceEventKind};

fn run(audio: &Audio, blocks: usize) -> Vec<f32> {
    let mut all = Vec::new();
    let mut block = vec![0.0f32; 256 * 2];
    for _ in 0..blocks {
        audio.update(0.005, Vec3::ZERO, Quat::IDENTITY);
        audio.pull(&mut block, 256);
        all.extend_from_slice(&block);
    }
    all
}

fn tone(seconds: f32) -> Sound {
    let frames = (48_000.0 * seconds) as usize;
    let pcm: Vec<f32> = (0..frames).map(|i| (i as f32 * 1000.0 * std::f32::consts::TAU / 48_000.0).sin() * 0.5).collect();
    Sound::from_pcm(1, 48_000, &pcm).expect("sound")
}

#[test]
fn a_marker_reports_when_playback_crosses_it() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    audio.record_voice_events(true);
    let voice = audio.play_sound(&tone(1.0), &PlayOptions { spatial: false, ..Default::default() }).expect("voice");
    let marker = audio.add_marker(voice, &Marker::at(0.2)).expect("marker");
    assert!(audio.add_marker(voice, &Marker::at(f64::NAN)).is_none(), "a NaN time is refused");

    run(&audio, 60); // 0.32 s
    let events = audio.take_voice_events(64);
    assert!(events.iter().any(|e| e.voice == voice && e.kind == VoiceEventKind::MarkerHit && e.marker == Some(marker)), "the marker hit is reported: {events:?}");
    assert!(audio.take_voice_events(64).is_empty(), "taking events empties the queue");
    assert!(audio.clock_seconds() > 0.2, "the audio clock advanced with the blocks");
}

#[test]
fn a_jump_marker_loops_the_voice_and_a_seek_is_reported() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    audio.record_voice_events(true);
    let voice = audio.play_sound(&tone(1.0), &PlayOptions { spatial: false, ..Default::default() }).expect("voice");
    audio.add_marker(voice, &Marker { action: MarkerAction::Jump { jump_seconds: 0.0 }, ..Marker::at(0.15) }).expect("jump marker");
    audio.seek(voice, 0.05);
    run(&audio, 50);
    let events = audio.take_voice_events(64);
    assert!(events.iter().filter(|e| e.kind == VoiceEventKind::Jumped).count() >= 1, "a seek or a jump marker shows up as a jump: {events:?}");
    assert!(!events.iter().any(|e| e.kind == VoiceEventKind::Finished), "a voice that keeps jumping back does not finish");
}

#[test]
fn a_loop_region_keeps_a_voice_alive_and_clearing_it_lets_it_end() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    audio.record_voice_events(true);
    let voice = audio.play_sound(&tone(0.3), &PlayOptions { spatial: false, ..Default::default() }).expect("voice");
    assert!(audio.set_loop(voice, 0.05, 0.15, None));
    assert!(!audio.set_loop(voice, 0.2, 0.1, None), "an inverted region is refused");
    run(&audio, 80); // well past the sound's own length
    let events = audio.take_voice_events(256);
    assert!(events.iter().any(|e| e.kind == VoiceEventKind::Looped), "the loop wrapped: {events:?}");
    assert!(!events.iter().any(|e| e.kind == VoiceEventKind::Finished), "a looping voice is still playing");
    audio.clear_loop(voice);
    run(&audio, 80);
    let after = audio.take_voice_events(256);
    assert!(after.iter().any(|e| e.kind == VoiceEventKind::Finished), "without the loop it reaches its end: {after:?}");
}

#[test]
fn mixing_controls_accept_good_values_and_refuse_bad_ones() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    assert!(audio.set_output_volume(0, 0.5));
    assert!(!audio.set_output_volume(5, 0.5), "no such output");
    assert!(!audio.set_output_volume(0, -1.0), "a negative volume");
    assert!(audio.set_output_volume(0, 1.0));

    let music = audio.create_bus("music", None, 1.0).expect("bus");
    let speech = audio.create_bus("speech", None, 1.0).expect("bus");
    audio.add_ducking(music, speech, 12.0, -40.0, 0.05, 0.4);
    let hall = audio.create_reverb_bus(0, "hall", 1.8, 1.0, 0.3, 1.0).expect("reverb bus");
    assert!(hall != music && hall != speech);
    assert!(audio.create_reverb_bus(0, "bad", 0.0, 1.0, 0.3, 1.0).is_none(), "a zero rt60");

    let voice = audio.play_sound(&tone(0.5), &PlayOptions { spatial: false, ..Default::default() }).expect("voice");
    audio.set_pitch_semitones(voice, 12.0);
    audio.fade_pitch(voice, 1.0, 0.1);
    audio.fade_volume(voice, 0.5, 0.1);
    run(&audio, 20);
    let tap = audio.output_tap(0, 512);
    assert_eq!(tap.len(), 512);
    assert!(tap.iter().any(|s| s.abs() > 0.0), "the tap holds what was mixed");
    assert!(audio.output_tap(9, 512).is_empty(), "no such output");
}
