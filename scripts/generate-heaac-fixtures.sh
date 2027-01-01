#!/usr/bin/env bash
set -euo pipefail

# Generates HE-AAC v1 (48 kHz stereo, 44.1 kHz mono) and HE-AAC v2 (44.1/48 kHz stereo)
# ADTS fixtures using ffmpeg + fdkaac (with full SBR/PS support).
# If system fdkaac rejects -p 5 / -p 29 (e.g. Ubuntu's restricted libfdk-aac2), builds
# mstorsjo/fdk-aac + nu774/fdkaac into a temporary prefix.

OUT_DIR="${1:-test/fixtures}"
mkdir -p "$OUT_DIR"

command -v ffmpeg >/dev/null 2>&1 || { echo "ffmpeg is required"; exit 1; }

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

ffmpeg -y -hide_banner -loglevel error -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=1" -ac 2 "$TMP_DIR/in_48k_s.wav"
ffmpeg -y -hide_banner -loglevel error -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=1" -ac 1 "$TMP_DIR/in_44k_m.wav"
ffmpeg -y -hide_banner -loglevel error -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=1" -ac 2 "$TMP_DIR/in_44k_s.wav"

FDKAAC_BIN=""
if command -v fdkaac >/dev/null 2>&1; then
  if fdkaac -p 29 -f 2 -b 32000 -o "$TMP_DIR/probe.aac" "$TMP_DIR/in_44k_s.wav" >/dev/null 2>&1; then
    FDKAAC_BIN="$(command -v fdkaac)"
    echo "Using system fdkaac: $FDKAAC_BIN"
  else
    echo "System fdkaac does not support HE-AAC v2 (-p 29); building fdk-aac + fdkaac in $TMP_DIR..."
  fi
fi

if [ -z "$FDKAAC_BIN" ]; then
  PREFIX="$TMP_DIR/prefix"
  git clone --depth 1 --branch v2.0.3 https://github.com/mstorsjo/fdk-aac.git "$TMP_DIR/fdk-aac"
  (
    cd "$TMP_DIR/fdk-aac"
    autoreconf -fiv
    ./configure --prefix="$PREFIX" --disable-shared --enable-static
    make -j"$(nproc)"
    make install
  )
  git clone --depth 1 --branch v1.0.5 https://github.com/nu774/fdkaac.git "$TMP_DIR/fdkaac"
  (
    cd "$TMP_DIR/fdkaac"
    autoreconf -fiv
    PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" \
      CPPFLAGS="-I$PREFIX/include" \
      LDFLAGS="-L$PREFIX/lib" \
      ./configure --prefix="$PREFIX"
    make -j"$(nproc)"
    make install
  )
  FDKAAC_BIN="$PREFIX/bin/fdkaac"
fi

# Profile 5 = HE-AAC (SBR), Profile 29 = HE-AAC v2 (SBR+PS), transport format 2 = ADTS
"$FDKAAC_BIN" -p 5  -f 2 -b 48000 -o "$OUT_DIR/heaac_v1_48000_stereo.aac" "$TMP_DIR/in_48k_s.wav"
"$FDKAAC_BIN" -p 5  -f 2 -b 32000 -o "$OUT_DIR/heaac_v1_44100_mono.aac"   "$TMP_DIR/in_44k_m.wav"
"$FDKAAC_BIN" -p 29 -f 2 -b 32000 -o "$OUT_DIR/heaac_v2_44100_stereo.aac" "$TMP_DIR/in_44k_s.wav"
"$FDKAAC_BIN" -p 29 -f 2 -b 32000 -o "$OUT_DIR/heaac_v2_48000_stereo.aac" "$TMP_DIR/in_48k_s.wav"

echo "Generated HE-AAC fixtures in $OUT_DIR:"
ls -lh "$OUT_DIR"/heaac_v*.aac
if command -v ffprobe >/dev/null 2>&1; then
  for f in "$OUT_DIR"/heaac_v*.aac; do
    echo "=== $f ==="
    ffprobe -v error -show_entries stream=profile,sample_rate,channels -of default=nw=1 "$f"
  done
fi
