import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import FAAD2NativeDecoder from '../lib/index.mjs'

const __dirname = dirname(fileURLToPath(import.meta.url))
const fixturesDir = join(__dirname, 'fixtures')
const ffmpegRef = JSON.parse(readFileSync(join(fixturesDir, 'ffmpeg-ref.json'), 'utf8'))

function getFfmpegRef(file, filePath, rate, channels) {
  if (process.env.FAAD2_USE_REF_JSON !== '1') {
    try {
      const ffPcmBuf = execFileSync(
        'ffmpeg',
        ['-v', 'error', '-i', filePath, '-f', 'f32le', '-acodec', 'pcm_f32le', '-'],
        { maxBuffer: 16 * 1024 * 1024 }
      )
      const ffTotalSamplesPerCh = ffPcmBuf.length / (4 * channels)
      return { duration: ffTotalSamplesPerCh / rate }
    } catch (err) {
      if (!err || err.code !== 'ENOENT') throw err
    }
  }
  const ref = ffmpegRef[file]
  assert.ok(ref, `Missing precomputed ffmpeg reference for ${file}`)
  return ref
}

function parseAllADTSFrames(data) {
  const frames = []
  let offset = 0
  while (offset + 7 <= data.length) {
    const syncword = (data[offset] << 4) | (data[offset + 1] >> 4)
    if (syncword !== 0xfff) break
    const frameLength =
      ((data[offset + 3] & 0x03) << 11) |
      (data[offset + 4] << 3) |
      ((data[offset + 5] >> 5) & 0x07)
    if (frameLength < 7 || offset + frameLength > data.length) break
    frames.push(data.subarray(offset, offset + frameLength))
    offset += frameLength
  }
  return frames
}

function stripADTS(frame) {
  const protectionAbsent = frame[1] & 0x01
  const headerSize = protectionAbsent ? 7 : 9
  return frame.subarray(headerSize)
}

// Regression: AAC-LC mono 24 kHz with explicit 5-byte ASC (13 08 56 E5 00, sbrPresentFlag=0)
// and raw ADTS-stripped frames: must report 24000 Hz, 1 channel, 235 audio + 1 priming, 0 errors.
test('regression: AAC-LC mono 24kHz ASC 13 08 56 E5 00 (236 raw packets, sync + async)', async () => {
  const data = readFileSync(join(fixturesDir, 'lc_24000_mono.aac'))
  const rawFrames = parseAllADTSFrames(data).slice(0, 236).map(stripADTS)
  assert.equal(rawFrames.length, 236, 'Expected 236 packets for regression test')

  const asc5 = Buffer.from([0x13, 0x08, 0x56, 0xe5, 0x00])

  // Sync check
  const dec = new FAAD2NativeDecoder()
  try {
    await dec.configure(asc5, false)
    let audioPackets = 0
    for (let i = 0; i < rawFrames.length; i++) {
      const res = dec.decode(rawFrames[i])
      if (i === 0) {
        assert.equal(res, null, 'Packet 0 must be priming null')
        assert.equal(dec.lastNullReason, 'priming')
        assert.equal(dec.lastErrorCode, 0)
        continue
      }
      assert.ok(res !== null, `Packet ${i} returned null (reason=${dec.lastNullReason}, err=${dec.lastErrorCode})`)
      assert.equal(res.sampleRate, 24000)
      assert.equal(res.channels, 1)
      assert.equal(res.samplesPerChannel, 1024)
      audioPackets++
    }
    assert.equal(audioPackets, 235)
    assert.equal(dec.lastErrorCode, 0)
  } finally {
    dec.destroy()
  }

  // Async batch check
  const asyncDec = new FAAD2NativeDecoder()
  try {
    await asyncDec.configure(asc5, false)
    const results = await asyncDec.decodeAsync(rawFrames)
    assert.equal(results.length, 236)
    assert.equal(results[0], null)
    let audioPackets = 0
    for (let i = 1; i < results.length; i++) {
      assert.ok(results[i] !== null, `Async packet ${i} returned null`)
      assert.equal(results[i].sampleRate, 24000)
      assert.equal(results[i].channels, 1)
      assert.equal(results[i].samplesPerChannel, 1024)
      audioPackets++
    }
    assert.equal(audioPackets, 235)
    assert.equal(asyncDec.lastErrorCode, 0)
  } finally {
    asyncDec.destroy()
  }
  console.log('  [regression] 24kHz mono ASC 13 08 56 E5 00: 235 audio + 1 priming, 24000 Hz, ch=1, 0 errors')

  // Also verify autoDetect=true preserves >2-byte non-ADTS ASC instead of truncating to 2 bytes
  const autoDec = new FAAD2NativeDecoder()
  try {
    await autoDec.configure(asc5, true)
    assert.equal(autoDec.decode(rawFrames[0]), null)
    const r = autoDec.decode(rawFrames[1])
    assert.ok(r !== null)
    assert.equal(r.sampleRate, 24000)
    assert.equal(r.channels, 1)
    assert.equal(r.samplesPerChannel, 1024)
  } finally {
    autoDec.destroy()
  }
})

// Expected implicit SBR behavior with 2-byte ASC (13 08, without trailing 56 E5 00)
test('regression: AAC-LC mono 24kHz ASC 13 08 (implicit SBR -> 48000 Hz)', async () => {
  const data = readFileSync(join(fixturesDir, 'lc_24000_mono.aac'))
  const rawFrames = parseAllADTSFrames(data).slice(0, 236).map(stripADTS)
  assert.equal(rawFrames.length, 236)

  const asc2 = Buffer.from([0x13, 0x08])
  const dec = new FAAD2NativeDecoder()
  try {
    await dec.configure(asc2, false)
    let audioPackets = 0
    for (let i = 0; i < rawFrames.length; i++) {
      const res = dec.decode(rawFrames[i])
      if (i === 0) {
        assert.equal(res, null)
        assert.equal(dec.lastNullReason, 'priming')
        continue
      }
      assert.ok(res !== null, `Packet ${i} returned null (reason=${dec.lastNullReason}, err=${dec.lastErrorCode})`)
      assert.equal(res.sampleRate, 48000)
      assert.equal(res.channels, 1)
      assert.equal(res.samplesPerChannel, 2048)
      audioPackets++
    }
    assert.equal(audioPackets, 235)
  } finally {
    dec.destroy()
  }
  console.log('  [regression] 24kHz mono ASC 13 08: 235 audio + 1 priming, 48000 Hz (implicit SBR), ch=1')
})

// Low sample rates with explicit 5-byte ASC (no SBR) verify sampleRate comes directly from info.samplerate
const EXPLICIT_LOW_RATES = [
  { file: 'lc_11025_stereo.aac', asc: [0x15, 0x10, 0x56, 0xe5, 0x00], expectedRate: 11025, expectedChannels: 2 },
  { file: 'lc_12000_stereo.aac', asc: [0x14, 0x90, 0x56, 0xe5, 0x00], expectedRate: 12000, expectedChannels: 2 }
]

// In faad2 2.11.4 (libfaad/common.c: get_sample_rate), only sr_index < 12 (96000..8000 Hz)
// is supported; sr_index 12 (7350 Hz) returns 0 and NeAACDecInit2 rejects it.
test('7350 Hz (sr_index 12) is rejected by faad2 2.11.4 get_sample_rate()', async () => {
  const data = readFileSync(join(fixturesDir, 'lc_7350_mono.aac'))
  const frames = parseAllADTSFrames(data)
  assert.ok(frames.length > 0)

  const dec = new FAAD2NativeDecoder()
  try {
    await assert.rejects(
      () => dec.configure(Buffer.from([0x16, 0x08, 0x56, 0xe5, 0x00]), false),
      /Failed to initialize FAAD2 decoder/
    )
    await assert.rejects(
      () => dec.configure(frames[0], true),
      /Failed to initialize FAAD2 decoder/
    )
  } finally {
    dec.destroy()
  }
})

for (const item of EXPLICIT_LOW_RATES) {
  test(`explicit ASC (no SBR) reports exact info.samplerate: ${item.expectedRate} Hz`, async () => {
    const data = readFileSync(join(fixturesDir, item.file))
    const rawFrames = parseAllADTSFrames(data).map(stripADTS)
    assert.ok(rawFrames.length > 2)

    const dec = new FAAD2NativeDecoder()
    try {
      await dec.configure(Buffer.from(item.asc), false)
      let decodedFrames = 0
      for (let i = 0; i < rawFrames.length; i++) {
        const res = dec.decode(rawFrames[i])
        if (i === 0) {
          assert.equal(res, null)
          assert.equal(dec.lastNullReason, 'priming')
          continue
        }
        assert.ok(res !== null, `Frame ${i} returned null (reason=${dec.lastNullReason}, err=${dec.lastErrorCode})`)
        assert.equal(res.sampleRate, item.expectedRate)
        assert.equal(res.channels, item.expectedChannels)
        assert.equal(res.samplesPerChannel, 1024)
        decodedFrames++
      }
      assert.equal(decodedFrames, rawFrames.length - 1)
      console.log(`  [explicit-rate] ${item.expectedRate} Hz ch=${item.expectedChannels}: ${decodedFrames}/${rawFrames.length} frames, 0 errors`)
    } finally {
      dec.destroy()
    }
  })
}

// Note: FAAD2 defaults to implicit SBR upsampling (dontUpSampleImplicitSBR = 0)
// for AAC-LC streams <= 24 kHz when using ADTS/2-byte ASC, so output sampleRate is 2x the core rate
// while preserving exact duration.
const SPECIAL_RATES = [
  { file: 'lc_11025_stereo.aac', coreRate: 11025, expectedOutputRate: 22050, expectedChannels: 2 },
  { file: 'lc_12000_stereo.aac', coreRate: 12000, expectedOutputRate: 24000, expectedChannels: 2 },
  { file: 'lc_24000_stereo.aac', coreRate: 24000, expectedOutputRate: 48000, expectedChannels: 2 }
]

for (const item of SPECIAL_RATES) {
  test(`special sample rate matches ffmpeg duration: core ${item.coreRate} Hz -> output ${item.expectedOutputRate} Hz`, async () => {
    const filePath = join(fixturesDir, item.file)
    const data = readFileSync(filePath)
    const frames = parseAllADTSFrames(data)
    assert.ok(frames.length > 2)

    const { duration: ffDuration } = getFfmpegRef(item.file, filePath, item.coreRate, item.expectedChannels)

    const dec = new FAAD2NativeDecoder()
    await dec.configure(frames[0])

    let nativeSamplesPerCh = 0
    let decodedFrames = 0
    let outRate = 0
    for (let i = 0; i < frames.length; i++) {
      const res = dec.decode(frames[i])
      if (i === 0) {
        // Confirmed in faad2/libfaad/decoder.c:
        //   hDecoder->frame++;
        //   if (hDecoder->object_type != LD && hDecoder->frame <= 1) hInfo->samples = 0;
        assert.equal(res, null, 'Frame 0 must return null (FAAD2 priming frame)')
        continue
      }
      assert.ok(res !== null, `Expected PCM for frame ${i}`)
      assert.equal(res.sampleRate, item.expectedOutputRate)
      assert.equal(res.channels, item.expectedChannels)
      outRate = res.sampleRate
      nativeSamplesPerCh += res.samplesPerChannel
      decodedFrames++
    }
    dec.destroy()

    assert.equal(decodedFrames, frames.length - 1, 'Only frame 0 should be dropped by FAAD2 priming')
    const oneFrameDuration = 1024 / item.coreRate
    const nativeDuration = nativeSamplesPerCh / outRate
    const durationDiff = Math.abs(nativeDuration - ffDuration)
    console.log(
      `  [sample-rate] core=${item.coreRate}Hz -> out=${outRate}Hz: ${decodedFrames}/${frames.length} frames, native=${nativeDuration.toFixed(4)}s vs ffmpeg=${ffDuration.toFixed(4)}s (diff=${durationDiff.toFixed(4)}s, 1frame=${oneFrameDuration.toFixed(4)}s)`
    )
    assert.ok(
      durationDiff <= oneFrameDuration + 0.005,
      `Duration diff (${durationDiff}s) exceeds 1 priming frame (${oneFrameDuration}s)`
    )
  })
}
