#!/bin/bash
# Generates the small audio-format fixtures under Audio/tests/data (needs ffmpeg).
D=/mnt/E/Projects/SturdyEngine5/Audio/tests/data
mkdir -p "$D"
sig() { n=$1; e=""; for i in $(seq 1 $n); do f=$((300+i*170)); e="$e${e:+|}0.$((3+i%3))*sin(2*PI*$f*t)"; done; echo "$e"; }
gen() { n=$1; shift; ffmpeg -hide_banner -v error -y -f lavfi -i "aevalsrc=$(sig $n):s=44100:d=0.15" "$@"; }
gen 2 -c:a pcm_s16le "$D/ref_stereo16.wav"
gen 1 -c:a pcm_s16le "$D/ref_mono16.wav"
gen 6 -c:a pcm_s24le -channel_layout 5.1 "$D/ref_5_1_24.wav"
gen 8 -c:a pcm_s24le -channel_layout 7.1 "$D/ref_7_1_24.wav"
for f in stereo16 mono16 5_1_24 7_1_24; do ffmpeg -hide_banner -v error -y -i "$D/ref_$f.wav" -c:a alac "$D/alac_$f.m4a"; done
# ALAC's 8-channel layout is 7.1 "wide" (C Lc Rc L R Ls Rs LFE); channels keep their order, only the label changes.
ffmpeg -hide_banner -v error -y -i "$D/ref_7_1_24.wav" -af "channelmap=channel_layout=7.1(wide)" -c:a alac "$D/alac_7_1_24.m4a"
ffmpeg -hide_banner -v error -y -i "$D/ref_stereo16.wav" -c:a aac -b:a 96k "$D/aac_stereo.m4a"
ffmpeg -hide_banner -v error -y -i "$D/ref_stereo16.wav" -c:a libmp3lame -b:a 192k "$D/stereo.mp3"
ffmpeg -hide_banner -v error -y -i "$D/ref_stereo16.wav" -c:a libvorbis -q:a 6 "$D/stereo.ogg"
ffmpeg -hide_banner -v error -y -i "$D/ref_stereo16.wav" -c:a libopus -b:a 128k "$D/stereo.opus"
ffmpeg -hide_banner -v error -y -i "$D/ref_stereo16.wav" -c:a flac "$D/stereo.flac"
ffmpeg -hide_banner -v error -y -i "$D/ref_stereo16.wav" -c:a pcm_s16be -f aiff "$D/stereo.aiff"
ls -l "$D"
du -sh "$D"
