#!/usr/bin/env bash
set -euo pipefail

# Generates HE-AAC v1 (48 kHz stereo, 44.1 kHz mono) and HE-AAC v2 (44.1/48 kHz stereo)
# ADTS fixtures using ffmpeg + fdkaac (libfdk-aac).
# Requires: ffmpeg, fdkaac

OUT_DIR="${1:-test/fixtures}"
mkdir -p "$OUT_DIR"

command -v ffmpeg >/dev/null 2>&1 || { echo "ffmpeg is required"; exit 1; }
command -v fdkaac >/dev/null 2>&1 || { echo "fdkaac is required"; exit 1; }

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

ffmpeg -y -hide_banner -loglevel error -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=1" -ac 2 "$TMP_DIR/in_48k_s.wav"
ffmpeg -y -hide_banner -loglevel error -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=1" -ac 1 "$TMP_DIR/in_44k_m.wav"
ffmpeg -y -hide_banner -loglevel error -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=1" -ac 2 "$TMP_DIR/in_44k_s.wav"

# Profile 5 = HE-AAC (SBR), Profile 29 = HE-AAC v2 (SBR+PS), transport format 2 = ADTS
fdkaac -p 5  -f 2 -b 48000 -o "$OUT_DIR/heaac_v1_48000_stereo.aac" "$TMP_DIR/in_48k_s.wav"
fdkaac -p 5  -f 2 -b 32000 -o "$OUT_DIR/heaac_v1_44100_mono.aac"   "$TMP_DIR/in_44k_m.wav"
fdkaac -p 29 -f 2 -b 32000 -o "$OUT_DIR/heaac_v2_44100_stereo.aac" "$TMP_DIR/in_44k_s.wav"
fdkaac -p 29 -f 2 -b 32000 -o "$OUT_DIR/heaac_v2_48000_stereo.aac" "$TMP_DIR/in_48k_s.wav"

echo "Generated HE-AAC fixtures in $OUT_DIR:"
ls -lh "$OUT_DIR"/heaac_v*.aac
