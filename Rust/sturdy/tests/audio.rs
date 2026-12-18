//! `sturdy::audio` against the statically bundled engine, headless (no device, no window): a stereo stream pushed from outside comes out of
//! the mix, a mono output folds a stereo stream, a bus mutes, and a starved stream keeps its voice.

use sturdy::audio::{Audio, ChannelLayout, OutputLayout, PlayOptions, StreamOptions};

fn pull_blocks(audio: &Audio, blocks: usize, channels: usize) -> Vec<f32> {
    let mut all = Vec::new();
    let mut block = vec![0.0f32; 256 * channels];
    for _ in 0..blocks {
        audio.pull(&mut block, 256);
        all.extend_from_slice(&block);
    }
    all
}

fn peak(samples: &[f32]) -> f32 {
    samples.iter().fold(0.0f32, |m, s| m.max(s.abs()))
}

#[test]
fn a_pushed_stereo_stream_is_mixed_to_the_output() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 44_100, layout: ChannelLayout::Stereo, ..Default::default() }).expect("stream");
    // Left only, 44.1 kHz: it must come out on the left, at the engine's rate.
    let mut frames = Vec::new();
    for _ in 0..44_100 {
        frames.push(0.5f32);
        frames.push(0.0f32);
    }
    assert_eq!(stream.push(&frames), 44_100);
    audio.play(&stream, &PlayOptions::default()).expect("voice");
    let out = pull_blocks(&audio, 20, 2);
    let left = peak(&out.iter().step_by(2).copied().collect::<Vec<_>>());
    let right = peak(&out.iter().skip(1).step_by(2).copied().collect::<Vec<_>>());
    assert!(left > 0.3, "left carries the audio (peak {left})");
    assert!(right < 0.01, "right stays silent (peak {right})");
}

#[test]
fn a_stereo_stream_folds_to_a_mono_output() {
    let audio = Audio::headless(OutputLayout::Mono, 48_000, 256).expect("engine");
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 48_000, layout: ChannelLayout::Stereo, ..Default::default() }).expect("stream");
    let frames: Vec<f32> = (0..48_000).flat_map(|_| [0.4f32, 0.4f32]).collect();
    stream.push(&frames);
    audio.play(&stream, &PlayOptions::default()).expect("voice");
    let out = pull_blocks(&audio, 20, 1);
    let level = peak(&out);
    assert!((level - 0.4 * 2.0 * std::f32::consts::FRAC_1_SQRT_2).abs() < 0.05, "L and R each at -3 dB sum to {level}");
}

#[test]
fn a_muted_bus_is_silent_and_a_starved_stream_keeps_its_voice() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 48_000, prefill_seconds: 0.01, ..Default::default() }).expect("stream");
    let bus = audio.create_bus("caller", None, 1.0).expect("bus");
    audio.play(&stream, &PlayOptions { bus: Some(bus), ..Default::default() }).expect("voice");
    // Nothing pushed yet: silence, but the voice stays.
    assert_eq!(peak(&pull_blocks(&audio, 10, 2)), 0.0);
    let frames: Vec<f32> = (0..4_800).flat_map(|_| [0.3f32, 0.3f32]).collect();
    stream.push(&frames);
    assert!(peak(&pull_blocks(&audio, 10, 2)) > 0.1, "the stream plays once data arrives after being starved");
    let (meter, _) = audio.bus_levels(bus);
    assert!(meter > 0.1, "the bus meter sees it ({meter})");
    audio.set_bus_muted(bus, true);
    let more: Vec<f32> = (0..4_800).flat_map(|_| [0.3f32, 0.3f32]).collect();
    stream.push(&more);
    let _ = pull_blocks(&audio, 4, 2); // let the mute settle
    assert!(peak(&pull_blocks(&audio, 10, 2)) < 0.001, "a muted bus is silent");
    // Run it dry (more is pulled than was ever pushed): the underrun is counted, and the voice is still there to play what comes next.
    let _ = pull_blocks(&audio, 60, 2);
    assert!(stream.stats().underruns > 0, "running dry is counted");
    audio.set_bus_muted(bus, false);
    let again: Vec<f32> = (0..4_800).flat_map(|_| [0.3f32, 0.3f32]).collect();
    stream.push(&again);
    assert!(peak(&pull_blocks(&audio, 20, 2)) > 0.1, "the voice survived the underrun and plays the next audio");
}

#[test]
fn effects_and_devices_are_reachable() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let kinds = sturdy::audio::effect_kinds();
    assert!(kinds.iter().any(|k| k == "compressor"), "the effect catalog lists a compressor: {kinds:?}");
    let bus = audio.create_bus("voice", None, 1.0).expect("bus");
    assert!(audio.add_bus_effect(bus, "compressor", &[]), "a compressor goes on a bus");
    assert!(!audio.add_bus_effect(bus, "no-such-effect", &[]), "an unknown effect is refused");
    // Enumerating devices must not panic on a machine without any; what it lists is the machine's business.
    let _ = sturdy::audio::playback_devices();
    let _ = sturdy::audio::capture_devices();
}

#[test]
fn a_microphone_opens_or_says_why_not() {
    // A build machine may have no microphone: both outcomes are fine, a panic or a hang is not.
    match sturdy::audio::Capture::start(None, 48_000, 1) {
        Ok(mut mic) => {
            assert!(mic.channels() >= 1 && mic.sample_rate() > 0);
            let mut frames = vec![0.0f32; 480 * mic.channels() as usize];
            let _ = mic.read(&mut frames);
        }
        Err(e) => assert!(!e.0.is_empty(), "the error says something"),
    }
}

#[test]
fn each_output_has_its_own_mix() {
    // Two outputs (think: speakers and a headset): a stream on the second output's bus is heard there and not on the first.
    let audio = Audio::headless_outputs(&[OutputLayout::Stereo, OutputLayout::Mono], 48_000, 256).expect("engine");
    assert_eq!(audio.output_count(), 2);
    let headset = audio.create_bus_on(1, "headset", None, 1.0).expect("a bus on the second output");
    assert_ne!(Some(headset), audio.master_bus_of(0));
    assert!(audio.master_bus_of(5).is_none(), "an unknown output has no master");
    let stream = audio.create_stream(&StreamOptions { channels: 1, sample_rate: 48_000, ..Default::default() }).expect("stream");
    stream.push(&vec![0.4f32; 48_000]);
    audio.play(&stream, &PlayOptions { bus: Some(headset), ..Default::default() }).expect("voice");
    let (mut first, mut second) = (0.0f32, 0.0f32);
    let (mut a, mut b) = (vec![0.0f32; 256 * 2], vec![0.0f32; 256]);
    for _ in 0..20 {
        audio.pull_output(0, &mut a, 256);
        audio.pull_output(1, &mut b, 256);
        first = first.max(peak(&a));
        second = second.max(peak(&b));
    }
    assert!(second > 0.3, "the second output carries the stream ({second})");
    assert!(first < 0.001, "the first output stays silent ({first})");
}

#[test]
fn a_384_khz_stream_passes_through_a_384_khz_engine() {
    // Ultra-high-fidelity: an engine at 384 kHz and a stream at 384 kHz meet sample for sample, ultrasonic content included.
    let audio = Audio::headless(OutputLayout::Stereo, 384_000, 0).expect("engine");
    let info = audio.info();
    assert_eq!(info.sample_rate, 384_000);
    assert_eq!(info.block_frames, 2048, "the block follows the rate");
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 384_000, buffer_seconds: 1.0, ..Default::default() }).expect("stream");
    let frames: Vec<f32> = (0..76_800).flat_map(|i| {
        let v = 0.3 * (2.0 * std::f32::consts::PI * 100_000.0 * i as f32 / 384_000.0).sin();
        [v, v]
    }).collect();
    assert_eq!(stream.push(&frames), 76_800);
    audio.play(&stream, &PlayOptions::default()).expect("voice");
    let mut block = vec![0.0f32; 2048 * 2];
    let mut loudest = 0.0f32;
    for _ in 0..20 {
        audio.pull(&mut block, 2048);
        loudest = loudest.max(peak(&block));
    }
    assert!((loudest - 0.3).abs() < 0.01, "the ultrasonic tone arrives at its level ({loudest})");
    assert!(audio.create_stream(&StreamOptions { channels: 2, sample_rate: 500_000, ..Default::default() }).is_err(), "beyond 384 kHz is refused");
    assert_eq!(sturdy::audio::MAX_SAMPLE_RATE, 384_000);
}

#[test]
fn every_part_describes_itself() {
    let audio = Audio::headless(OutputLayout::Surround5_1, 48_000, 256).expect("engine");
    let bus = audio.create_bus("caller", None, 0.7).expect("bus");
    assert!(audio.add_bus_effect(bus, "compressor", &[("threshold", -25.0)]));
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 96_000, layout: ChannelLayout::Stereo, ..Default::default() }).expect("stream");
    stream.push(&vec![0.2f32; 96_000]);
    let voice = audio.play(&stream, &PlayOptions { bus: Some(bus), ..Default::default() }).expect("voice");
    let mut block = vec![0.0f32; 256 * 6];
    for _ in 0..8 {
        audio.pull(&mut block, 256);
    }
    let engine = audio.describe();
    assert!(engine.starts_with('{') && engine.contains("\"sample_rate\":48000") && engine.contains("\"name\":\"caller\"") && engine.contains("\"role\":\"lfe\""));
    let described_bus = audio.describe_bus(bus).expect("a bus describes itself");
    assert!(described_bus.contains("\"kind\":\"compressor\"") && described_bus.contains("\"threshold\"") && described_bus.contains("\"gain_reduction\""));
    let described_voice = audio.describe_voice(voice).expect("a voice describes itself");
    assert!(described_voice.contains("\"state\":\"playing\"") && described_voice.contains("\"kind\":\"live\"") && described_voice.contains("\"input_rate\""));
    assert_eq!(audio.voices(), vec![voice]);
    assert!(audio.buses().contains(&bus) && audio.buses().len() == 2);
    let described_stream = stream.describe();
    assert!(described_stream.contains("\"anti_aliased\"") && described_stream.contains("\"underruns\""));
    assert!(audio.describe_output(0).is_some() && audio.describe_output(9).is_none());
    assert!(sturdy::audio::effect_catalog().contains("\"kind\":\"limiter\""));
    audio.stop(voice, 0.0);
    for _ in 0..4 {
        audio.pull(&mut block, 256);
    }
}

#[test]
fn bad_streams_are_refused() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    assert!(audio.create_stream(&StreamOptions { channels: 0, ..Default::default() }).is_err());
    assert!(audio.create_stream(&StreamOptions { channels: 3, layout: ChannelLayout::Stereo, ..Default::default() }).is_err());
}

// ---- your own nodes, graphs and game parameters ------------------------------------------------------------------------------------------------

use sturdy::audio::{Block, Curve, Effect, EffectNode, GameParameters, Graph, KeyBlock, ParameterDef, Sound, Source, SourceNode};

struct Gain {
    gain: f32,
}

impl EffectNode for Gain {
    fn process(&mut self, block: &mut Block<'_>) {
        for channel in block.channels_mut() {
            for sample in channel {
                *sample *= self.gain;
            }
        }
    }
    fn set_parameter(&mut self, index: usize, value: f32) {
        if index == 0 {
            self.gain = value;
        }
    }
    fn latency_frames(&self) -> u32 {
        11
    }
}

struct Constant {
    value: f32,
}

impl SourceNode for Constant {
    fn read(&mut self, block: &mut Block<'_>) -> usize {
        block.fill(self.value);
        block.frames()
    }
}

#[test]
fn an_effect_written_in_rust_runs_on_a_bus_and_takes_parameters() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let bus = audio.create_bus("mine", None, 1.0).expect("bus");
    let effect = Effect::custom("Rust gain", &[ParameterDef::new("gain", 0.0, 2.0, 0.5).with_unit("x")], Gain { gain: 1.0 });
    assert!(audio.add_effect(bus, effect));
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 48_000, ..Default::default() }).expect("stream");
    stream.push(&vec![0.8f32; 2 * 48_000]);
    audio.play(&stream, &PlayOptions { bus: Some(bus), ..Default::default() }).expect("voice");
    let mut block = vec![0.0f32; 256 * 2];
    let mut level = 0.0f32;
    for _ in 0..12 {
        audio.pull(&mut block, 256);
        level = peak(&block);
    }
    // The parameter defaulted to 0.5 and was handed to the node when it was prepared.
    assert!((level - 0.4).abs() < 0.02, "the node halved the signal ({level})");
    let described = audio.describe_bus(bus).expect("described");
    assert!(described.contains("\"name\":\"Rust gain\"") && described.contains("\"name\":\"gain\"") && described.contains("\"latency_frames\":11"));
}

#[test]
fn a_generator_written_in_rust_plays_and_a_panicking_node_cannot_take_the_engine_down() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let source = Source::custom(1, 48_000, false, Constant { value: 0.25 }).expect("source");
    audio.play_source(&source, &PlayOptions::default()).expect("voice");
    let mut block = vec![0.0f32; 256 * 2];
    for _ in 0..6 {
        audio.pull(&mut block, 256);
    }
    assert!(peak(&block) > 0.1, "the generator is heard");

    struct Boom;
    impl EffectNode for Boom {
        fn process(&mut self, _block: &mut Block<'_>) {
            panic!("a bug in a node");
        }
    }
    let bus = audio.create_bus("boom", None, 1.0).expect("bus");
    assert!(audio.add_effect(bus, Effect::custom("Boom", &[], Boom)));
    let stream = audio.create_stream(&StreamOptions { channels: 2, sample_rate: 48_000, ..Default::default() }).expect("stream");
    stream.push(&vec![0.3f32; 2 * 48_000]);
    audio.play(&stream, &PlayOptions { bus: Some(bus), ..Default::default() }).expect("voice");
    for _ in 0..6 {
        audio.pull(&mut block, 256); // the panic is caught: the block passes through and the engine keeps going
    }
    assert!(peak(&block) > 0.1);
}

#[test]
fn a_graph_ducks_music_under_speech_and_runs_as_a_source() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let music = Source::custom(1, 48_000, false, Constant { value: 0.5 }).expect("music");
    let speech = Source::custom(1, 48_000, false, Constant { value: 0.4 }).expect("speech");
    let mut graph = Graph::new();
    let m = graph.add_source(&music, "music").expect("node");
    let s = graph.add_source(&speech, "speech").expect("node");
    let duck = graph.add_ducker(1, -30.0, 20.0, 1.0, 30.0, "duck").expect("node");
    let out = graph.add_output(1, "out").expect("node");
    assert!(graph.connect(m, duck, 0, 1.0) && graph.connect(s, duck, 1, 1.0) && graph.connect(duck, out, 0, 1.0));
    assert!(!graph.connect(out, m, 0, 1.0), "nonsense is refused");
    graph.compile().expect("compiles");
    assert!(graph.parameter_names().iter().any(|n| n == "duck.depth"));
    let source = graph.as_source(&audio).expect("source");
    audio.play_source(&source, &PlayOptions::default()).expect("voice");
    let mut block = vec![0.0f32; 256 * 2];
    for _ in 0..30 {
        audio.pull(&mut block, 256);
    }
    // 0.5 ducked by 20 dB is 0.05 (and mono feeds both speakers at -3 dB, then ~0.035): well under the unducked level.
    assert!(peak(&block) < 0.1 && peak(&block) > 0.005, "the music sits under the speech ({})", peak(&block));
    assert!(graph.describe().contains("\"name\":\"duck\""));

    let mut loops = Graph::new();
    let a = loops.add_mixer(1, "a").unwrap();
    let b = loops.add_mixer(1, "b").unwrap();
    assert!(loops.connect(a, b, 0, 1.0) && loops.connect(b, a, 0, 1.0));
    assert!(loops.compile().is_err(), "a loop without a feedback node is refused");
}

#[test]
fn game_values_drive_a_graph_and_a_bus_through_curves() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let mut graph = Graph::new();
    let input = graph.add_input(1, "in").unwrap();
    let output = graph.add_output(1, "out").unwrap();
    let trim = graph.add_effect(Effect::catalog("gain_pan", &[]).expect("catalog"), 1, "trim").unwrap();
    assert!(graph.connect(input, trim, 0, 1.0) && graph.connect(trim, output, 0, 1.0));
    graph.compile().expect("compiles");
    let bus = audio.create_bus("game", None, 1.0).expect("bus");
    let game = GameParameters::new(&audio);
    let danger = game.define("danger", 0.0, 1.0, 0.0).expect("parameter");
    assert!(game.bind_graph(danger, &graph, "trim.gain", &Curve::linear(0.0, 1.0, 0.0, -24.0), 0.0).is_some());
    assert!(game.bind_graph(danger, &graph, "no.such", &Curve::identity(), 0.0).is_none(), "an unknown graph parameter is refused");
    assert!(game.bind_bus_volume(danger, bus, &Curve::through(&[(0.0, 1.0), (1.0, 0.2)]), 0.0).is_some());
    let seen = std::sync::Arc::new(std::sync::Mutex::new(0.0f32));
    let sink = seen.clone();
    assert!(game.bind_callback(danger, move |v| *sink.lock().unwrap() = v, &Curve::linear(0.0, 1.0, 0.0, 100.0), 0.0).is_some());
    assert!(game.set(danger, 0.5) && !game.set(danger, f32::NAN));
    game.update(0.016);
    let described = audio.describe_bus(bus).unwrap();
    assert!(described.contains("\"volume\":0.6"), "the bus volume followed the game value: {described}");
    assert!((*seen.lock().unwrap() - 50.0).abs() < 0.01, "and the closure got the mapped value");
    assert!(game.describe().contains("\"name\":\"danger\""));
    let _ = KeyBlock::channels; // the key type is public for sidechain nodes
}

#[test]
fn a_patch_from_json_plays_and_has_live_controls() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let wind = Source::patch(
        &audio,
        r#"{ "nodes": [
            {"id": "level", "type": "param", "name": "level", "default": 0.2, "min": 0, "max": 1},
            {"id": "air", "type": "noise", "color": "brown", "seed": 3},
            {"id": "out", "type": "multiply", "a": "air", "b": "level"} ], "output": "out" }"#,
    )
    .expect("a patch");
    audio.play_source(&wind, &PlayOptions::default()).expect("voice");
    let mut block = vec![0.0f32; 256 * 2];
    for _ in 0..20 {
        audio.pull(&mut block, 256);
    }
    let quiet = peak(&block);
    assert!(quiet > 0.0, "the patch makes sound");
    assert!(wind.set_parameter("level", 1.0) && !wind.set_parameter("nothing", 1.0));
    for _ in 0..40 {
        audio.pull(&mut block, 256);
    }
    assert!(peak(&block) > quiet * 1.5, "its control makes it louder ({} -> {})", quiet, peak(&block));
    assert!(wind.describe().contains("\"kind\":\"patch\"") && wind.describe().contains("parameter.level"));
    let broken = Source::patch(&audio, r#"{"nodes":[{"id":"w","type":"waveshape","input":1,"shape":"zigzag"}],"output":"w"}"#);
    assert!(broken.err().is_some_and(|e| e.0.contains("zigzag")), "a mistake is named");
}

fn crossings(samples: &[f32]) -> usize {
    samples.windows(2).filter(|w| (w[0] < 0.0) != (w[1] < 0.0)).count()
}

#[test]
fn sounds_play_and_feed_granular_patches() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let pcm: Vec<f32> = (0..48_000).map(|i| 0.8 * (2.0 * std::f32::consts::PI * 500.0 * i as f32 / 48_000.0).sin()).collect();
    let sound = Sound::from_pcm(1, 48_000, &pcm).expect("sound");
    assert_eq!((sound.channels(), sound.sample_rate(), sound.frames()), (1, 48_000, 48_000));
    assert!((sound.duration_seconds() - 1.0).abs() < 1e-9);
    assert!(Sound::from_pcm(0, 48_000, &pcm).is_err() && Sound::load("/definitely/not/a/file.wav").is_err());

    let voice = audio.play_sound(&sound, &PlayOptions { looping: true, ..Default::default() }).expect("voice");
    let mut block = vec![0.0f32; 256 * 2];
    for _ in 0..8 {
        audio.pull(&mut block, 256);
    }
    assert!(peak(&block) > 0.1, "the sound plays");
    audio.stop(voice, 0.0);

    // Grains of the same sound, at the recording's pitch and an octave up.
    let mut grains = |pitch: f32| {
        let json = format!(
            r#"{{"nodes":[{{"id":"g","type":"granular","sound":"tone","position":0.4,"density":80,"grain_seconds":0.05,"pitch":{pitch},"position_jitter":0.02,"seed":9}}],"output":"g"}}"#
        );
        let source = Source::patch_with_sounds(&audio, &json, &[("tone", &sound)]).expect("granular patch");
        let voice = audio.play_source(&source, &PlayOptions::default()).expect("voice");
        let mut left = Vec::new();
        for i in 0..120 {
            audio.pull(&mut block, 256);
            if i >= 30 {
                left.extend(block.chunks(2).map(|f| f[0]));
            }
        }
        audio.stop(voice, 0.0); // so the next measurement hears only its own grains
        for _ in 0..4 {
            audio.pull(&mut block, 256);
        }
        left
    };
    let plain = crossings(&grains(1.0)) as f32;
    let octave = crossings(&grains(2.0)) as f32;
    assert!(octave > plain * 1.6 && octave < plain * 2.4, "an octave up doubles the zero crossings ({plain} -> {octave})");
    let missing = Source::patch(&audio, r#"{"nodes":[{"id":"g","type":"granular","sound":"nowhere","position":0.5,"density":20}],"output":"g"}"#);
    assert!(missing.err().is_some_and(|e| e.0.contains("nowhere")), "a sound the patch names but was not given is an error");
}

#[test]
fn multichannel_patches_per_voice_effects_and_the_realtime_watch() {
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");

    // A stereo patch: 300 Hz left, 700 Hz right.
    let stereo = Source::patch(
        &audio,
        r#"{"nodes":[{"id":"l","type":"oscillator","waveform":"sine","frequency":300},{"id":"r","type":"oscillator","waveform":"sine","frequency":700}],"outputs":["l","r"]}"#,
    )
    .expect("patch");
    audio.play_source(&stereo, &PlayOptions::default()).expect("voice");
    let mut block = vec![0.0f32; 256 * 2];
    let (mut left, mut right) = (Vec::new(), Vec::new());
    for i in 0..60 {
        audio.pull(&mut block, 256);
        if i >= 10 {
            left.extend(block.chunks(2).map(|f| f[0]));
            right.extend(block.chunks(2).map(|f| f[1]));
        }
    }
    assert!(crossings(&right) as f32 > crossings(&left) as f32 * 2.0, "each channel has its own oscillator ({} vs {})", crossings(&left), crossings(&right));

    // An effect of yours on one voice only (a clean engine: one plain voice, one with the effect, levels compared through a bus each).
    let clean = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let plain_bus = clean.create_bus("plain", None, 1.0).expect("bus");
    let shaped_bus = clean.create_bus("shaped", None, 1.0).expect("bus");
    let loud = Source::custom(1, 48_000, false, Constant { value: 0.8 }).expect("source");
    let loud_too = Source::custom(1, 48_000, false, Constant { value: 0.8 }).expect("source");
    clean.play_source(&loud, &PlayOptions { bus: Some(plain_bus), ..Default::default() }).expect("voice");
    let shaped = clean.play_source(&loud_too, &PlayOptions { bus: Some(shaped_bus), ..Default::default() }).expect("voice");
    assert!(clean.add_voice_effect(shaped, Effect::custom("Quarter", &[], Gain { gain: 0.25 })));
    let mut scratch = vec![0.0f32; 256 * 2];
    for _ in 0..12 {
        clean.pull(&mut scratch, 256);
    }
    let (plain_level, _) = clean.bus_levels(plain_bus);
    let (shaped_level, _) = clean.bus_levels(shaped_bus);
    assert!(plain_level > 0.4 && shaped_level < plain_level * 0.4, "only the voice with the effect is quieter ({plain_level} vs {shaped_level})");
    assert!(clean.describe_voice(shaped).expect("described").contains("\"name\":\"Quarter\""), "and the voice lists its effect");

    // A node that cannot keep up is watched, bypassed and reported.
    struct Slow;
    impl EffectNode for Slow {
        fn process(&mut self, block: &mut Block<'_>) {
            std::thread::sleep(std::time::Duration::from_millis(9)); // a 256-frame block lasts 5.3 ms
            block.fill(0.0);
        }
    }
    let bus = audio.create_bus("slow", None, 1.0).expect("bus");
    assert!(audio.add_effect(bus, Effect::custom("Slow", &[], Slow)));
    let feed = Source::custom(1, 48_000, false, Constant { value: 0.5 }).expect("source");
    audio.play_source(&feed, &PlayOptions { bus: Some(bus), ..Default::default() }).expect("voice");
    for _ in 0..60 {
        audio.pull(&mut block, 256);
    }
    let bus_info = audio.describe_bus(bus).expect("bus");
    assert!(bus_info.contains("\"bypassed\"") && bus_info.contains("\"overruns\""), "the slow node reports its timing: {bus_info}");
    let bypassed = bus_info.split("\"name\":\"bypassed\",\"value\":").nth(1).map(|s| s.starts_with("true")).unwrap_or(false);
    assert!(bypassed, "and has been bypassed after overrunning block after block");
}

/// Drops `value` on a fresh thread and fails the test if that does not return: a hung close cannot be joined, so the process exits.
fn drop_on_new_thread<T: Send + 'static>(value: T) -> std::time::Duration {
    let (done, finished) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        let begin = std::time::Instant::now();
        drop(value);
        let _ = done.send(begin.elapsed());
    });
    match finished.recv_timeout(std::time::Duration::from_secs(10)) {
        Ok(took) => took,
        Err(_) => {
            eprintln!("closing the microphone did not return within 10 s");
            std::process::exit(1);
        }
    }
}

#[test]
fn a_microphone_closes_promptly_from_any_thread() {
    // Opened on a thread that exits, read on a second, dropped on a third; then many open/close cycles. A build machine without a
    // microphone skips the check.
    let Ok(Ok(mic)) = std::thread::spawn(|| sturdy::audio::Capture::start(None, 48_000, 2)).join() else {
        eprintln!("skipped: no capture device");
        return;
    };
    let mic = std::thread::spawn(move || {
        let mut mic = mic;
        let mut samples = vec![0.0f32; 480 * 2];
        let end = std::time::Instant::now() + std::time::Duration::from_secs(3);
        while std::time::Instant::now() < end {
            mic.read(&mut samples);
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        mic
    })
    .join()
    .expect("reader thread");
    let took = drop_on_new_thread(mic);
    assert!(took.as_secs_f64() < 2.0, "closing the microphone took {took:?}");

    for cycle in 0..20u64 {
        let mic = sturdy::audio::Capture::start(None, 48_000, 2).expect("a microphone that opened once opens again");
        std::thread::sleep(std::time::Duration::from_millis(cycle % 4 * 50));
        let took = if cycle % 2 == 0 {
            let begin = std::time::Instant::now();
            drop(mic);
            begin.elapsed()
        } else {
            drop_on_new_thread(mic)
        };
        assert!(took.as_secs_f64() < 2.0, "cycle {cycle}: closing took {took:?}");
    }
}
