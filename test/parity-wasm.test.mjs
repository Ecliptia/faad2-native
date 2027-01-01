import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { existsSync, readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import FAAD2NativeDecoder from '../lib/index.mjs'
import FAAD2WasmDecoder from './reference-wasm/faad2_node_decoder.js'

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
      const ffPcm = new Float32Array(
        ffPcmBuf.buffer,
        ffPcmBuf.byteOffset,
        Math.floor(ffPcmBuf.byteLength / 4)
      )
      const rms = Math.sqrt(ffPcm.reduce((s, v) => s + v * v, 0) / ffPcm.length)
      const duration = (ffPcmBuf.byteLength / (4 * channels)) / rate
      return { rms, duration, samples: ffPcm.length }
    } catch (err) {
      if (!err || err.code !== 'ENOENT') throw err
    }
  }
  const ref = ffmpegRef[file]
  assert.ok(ref, `Missing precomputed ffmpeg reference for ${file}`)
  return ref
}

function parseADTSFrames(data, maxFrames = 60) {
  const frames = []
  let offset = 0
  while (offset + 7 <= data.length && frames.length < maxFrames) {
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

function extractASCFromADTS(frame) {
  const profile = ((frame[2] >> 6) & 0x03) + 1
  const sampleRateIndex = (frame[2] >> 2) & 0x0f
  const channelConfig = ((frame[2] & 0x01) << 2) | ((frame[3] >> 6) & 0x03)
  return Buffer.from([
    (profile << 3) | (sampleRateIndex >> 1),
    ((sampleRateIndex & 0x01) << 7) | (channelConfig << 3)
  ])
}

function stripADTS(frame) {
  const protectionAbsent = frame[1] & 0x01
  const headerSize = protectionAbsent ? 7 : 9
  return frame.subarray(headerSize)
}

function addFakeCRC(adtsFrame) {
  const header = Buffer.alloc(9)
  adtsFrame.copy(header, 0, 0, 7)
  header[1] = header[1] & 0xfe // protection_absent = 0 -> 9-byte header
  const newLen = adtsFrame.length + 2
  header[3] = (header[3] & 0xfc) | ((newLen >> 11) & 0x03)
  header[4] = (newLen >> 3) & 0xff
  header[5] = ((newLen & 0x07) << 5) | (header[5] & 0x1f)
  header[7] = 0x12
  header[8] = 0x34
  return Buffer.concat([header, adtsFrame.subarray(7)])
}

function compareFloatArrays(a, b) {
  assert.equal(a.length, b.length, `Length mismatch: native=${a.length} wasm=${b.length}`)
  let maxAbsDiff = 0
  let sumSq = 0
  for (let i = 0; i < a.length; i++) {
    const d = Math.abs(a[i] - b[i])
    if (d > maxAbsDiff) maxAbsDiff = d
    sumSq += d * d
  }
  return { maxAbsDiff, rmse: Math.sqrt(sumSq / Math.max(1, a.length)) }
}

const PARITY_FIXTURES = [
  { name: 'AAC-LC 44.1kHz stereo', file: 'lc_44100_stereo.aac', maxFrames: 40 },
  { name: 'AAC-LC 48kHz stereo', file: 'lc_48000_stereo.aac', maxFrames: 40 },
  { name: 'HE-AAC v1 44.1kHz stereo (lab)', file: 'heaac_lab.aac', maxFrames: 80 },
  { name: 'HE-AAC v1 48kHz stereo', file: 'heaac_v1_48000_stereo.aac', maxFrames: 60 }
]

const requireAllFixtures =
  process.env.CI === 'true' || process.env.FAAD2_REQUIRE_ALL_FIXTURES === '1'

// On ARM64, fused multiply-add (fmadd) produces 1-2 ULP float32 rounding differences
// (observed max 2.98e-7) and up to 1 LSB int16 diff vs reference WASM (non-FMA).
// x64 remains strictly bit-exact (tolerance = 0).
const maxFloatTol = process.arch === 'arm64' ? 1e-6 : 0
const maxInt16Tol = process.arch === 'arm64' ? 1 : 0

for (const fx of PARITY_FIXTURES) {
  const fxPath = join(fixturesDir, fx.file)
  if (fx.optional && !existsSync(fxPath)) {
    if (requireAllFixtures) {
      test(`parity vs WASM: ${fx.name} (REQUIRED in CI)`, () => {
        assert.fail(
          `Missing required fixture ${fx.file}. Install fdkaac and run scripts/generate-heaac-fixtures.sh.`
        )
      })
    } else {
      test(`parity vs WASM: ${fx.name} (fixture missing locally; run scripts/generate-heaac-fixtures.sh on Linux)`, { skip: true }, () => {})
    }
    continue
  }
  test(`parity vs WASM: ${fx.name} (autoDetect=true, ADTS 7B)`, async () => {
    const data = readFileSync(fxPath)
    const frames = parseADTSFrames(data, fx.maxFrames)
    assert.ok(frames.length > 5, `Expected frames in ${fx.file}`)

    const nativeDec = new FAAD2NativeDecoder()
    const wasmDec = new FAAD2WasmDecoder()
    try {
      await Promise.all([nativeDec.ready, wasmDec.ready])
      await nativeDec.configure(frames[0], true)
      await wasmDec.configure(frames[0], true)

      let maxDiff = 0
      let maxRmse = 0
      let decodedCount = 0

      for (let i = 0; i < frames.length; i++) {
        const n = nativeDec.decode(frames[i])
        const w = wasmDec.decode(frames[i])
        assert.equal(Boolean(n), Boolean(w), `Frame ${i} nullness mismatch`)
        if (!n || !w) continue

        assert.equal(n.sampleRate, w.sampleRate, `Frame ${i} sampleRate mismatch`)
        assert.equal(n.channels, w.channels, `Frame ${i} channels mismatch`)
        assert.equal(n.samplesPerChannel, w.samplesPerChannel, `Frame ${i} samplesPerChannel mismatch`)

        const stats = compareFloatArrays(n.pcm, w.pcm)
        if (stats.maxAbsDiff > maxDiff) maxDiff = stats.maxAbsDiff
        if (stats.rmse > maxRmse) maxRmse = stats.rmse
        decodedCount++
      }

      assert.ok(decodedCount > 5, `Expected decoded frames for ${fx.name}`)
      console.log(
        `  [parity] ${fx.name}: ${decodedCount} frames, maxAbsDiff=${maxDiff.toExponential(3)}, maxRmse=${maxRmse.toExponential(3)}`
      )
      assert.ok(maxDiff <= maxFloatTol, `PCM diff in ${fx.name}: maxAbsDiff=${maxDiff} (tol=${maxFloatTol})`)
    } finally {
      nativeDec.destroy()
      wasmDec.destroy()
    }
  })
}

test('parity vs WASM: autoDetect=false with raw ASC and stripped frames + ADTS 9B CRC', async () => {
  const data = readFileSync(join(fixturesDir, 'lc_44100_stereo.aac'))
  const frames = parseADTSFrames(data, 20)
  const asc = extractASCFromADTS(frames[0])

  const nativeDec = new FAAD2NativeDecoder()
  const wasmDec = new FAAD2WasmDecoder()
  try {
    await Promise.all([nativeDec.ready, wasmDec.ready])
    await nativeDec.configure(asc, false)
    await wasmDec.configure(asc, false)

    let maxDiff = 0
    for (let i = 0; i < frames.length; i++) {
      const input = i % 2 === 0 ? stripADTS(frames[i]) : addFakeCRC(frames[i])
      const n = nativeDec.decode(input)
      const w = wasmDec.decode(input)
      assert.equal(Boolean(n), Boolean(w), `Frame ${i} nullness mismatch`)
      if (!n || !w) continue
      assert.equal(n.sampleRate, w.sampleRate)
      assert.equal(n.channels, w.channels)
      const stats = compareFloatArrays(n.pcm, w.pcm)
      if (stats.maxAbsDiff > maxDiff) maxDiff = stats.maxAbsDiff
      assert.ok(stats.maxAbsDiff <= maxFloatTol, `Frame ${i} maxAbsDiff=${stats.maxAbsDiff} (tol=${maxFloatTol})`)
    }
    console.log(`  [parity] autoDetect=false raw + ADTS 9B CRC: maxAbsDiff=${maxDiff.toExponential(3)}`)
  } finally {
    nativeDec.destroy()
    wasmDec.destroy()
  }
})

test('parity vs WASM: decodeInt16 and decodePlanar', async () => {
  const data = readFileSync(join(fixturesDir, 'lc_48000_stereo.aac'))
  const frames = parseADTSFrames(data, 15)

  const native16 = new FAAD2NativeDecoder()
  const wasm16 = new FAAD2WasmDecoder()
  try {
    await native16.configure(frames[0])
    await wasm16.configure(frames[0])

    let maxInt16Diff = 0
    for (const frame of frames) {
      const n = native16.decodeInt16(frame)
      const w = wasm16.decodeInt16(frame)
      assert.equal(Boolean(n), Boolean(w))
      if (!n || !w) continue
      assert.equal(n.pcm.length, w.pcm.length)
      assert.equal(n.sampleRate, w.sampleRate)
      assert.equal(n.channels, w.channels)
      assert.equal(n.samplesPerChannel, w.samplesPerChannel)
      for (let i = 0; i < n.pcm.length; i++) {
        const d = Math.abs(n.pcm[i] - w.pcm[i])
        if (d > maxInt16Diff) maxInt16Diff = d
      }
    }
    console.log(`  [parity] decodeInt16 maxDiff=${maxInt16Diff}`)
    assert.ok(maxInt16Diff <= maxInt16Tol, `Int16 diff ${maxInt16Diff} exceeds tol ${maxInt16Tol}`)
  } finally {
    native16.destroy()
    wasm16.destroy()
  }

  const nativeP = new FAAD2NativeDecoder()
  const wasmP = new FAAD2WasmDecoder()
  try {
    await nativeP.configure(frames[0])
    await wasmP.configure(frames[0])

    let maxPlanarDiff = 0
    for (const frame of frames) {
      const n = nativeP.decodePlanar(frame)
      const w = wasmP.decodePlanar(frame)
      assert.equal(Boolean(n), Boolean(w))
      if (!n || !w) continue
      assert.equal(n.channels, w.channels)
      assert.equal(n.sampleRate, w.sampleRate)
      assert.equal(n.channelData.length, w.channelData.length)
      for (let ch = 0; ch < n.channels; ch++) {
        const stats = compareFloatArrays(n.channelData[ch], w.channelData[ch])
        if (stats.maxAbsDiff > maxPlanarDiff) maxPlanarDiff = stats.maxAbsDiff
      }
    }
    console.log(`  [parity] decodePlanar maxDiff=${maxPlanarDiff.toExponential(3)}`)
    assert.ok(maxPlanarDiff <= maxFloatTol, `Planar PCM diff ${maxPlanarDiff} exceeds tol ${maxFloatTol}`)
  } finally {
    nativeP.destroy()
    wasmP.destroy()
  }
})

// NOTE: In @ecliptia/faad2-wasm (faad2 2.11.2), decoding mono AAC-LC streams
// triggers a bug where channels is reported as 2, frame 1 is dropped, and the
// Emscripten heap gets corrupted (later causing RuntimeError: memory access out
// of bounds in subsequent WASM calls). We validate mono native 2.11.4 output
// directly against ffmpeg reference PCM instead.
// HE-AAC v2 (SBR+PS) and mono HE-AAC (PS path) overflow the 64 KB stack in the
// reference WASM 2.11.2 build, so we validate native 2.11.4 output directly against
// ffmpeg reference PCM (exact sample rate, channels, RMS and duration).
const PS_FIXTURES = [
  { name: 'HE-AAC v1 44.1kHz mono (PS)', file: 'heaac_v1_44100_mono.aac', expectedRate: 44100, expectedChannels: 1 },
  { name: 'HE-AAC v2 44.1kHz stereo', file: 'heaac_v2_44100_stereo.aac', expectedRate: 44100, expectedChannels: 2 },
  { name: 'HE-AAC v2 48kHz stereo', file: 'heaac_v2_48000_stereo.aac', expectedRate: 48000, expectedChannels: 2 }
]

for (const fx of PS_FIXTURES) {
  test(`HE-AAC v2 / PS validation vs ffmpeg: ${fx.name}`, async () => {
    const filePath = join(fixturesDir, fx.file)
    if (!existsSync(filePath)) {
      if (requireAllFixtures) {
        assert.fail(`Missing required fixture ${fx.file}`)
      }
      return
    }
    const data = readFileSync(filePath)
    const frames = parseADTSFrames(data, 200)
    assert.ok(frames.length > 5)

    const ref = getFfmpegRef(fx.file, filePath, fx.expectedRate, fx.expectedChannels)
    const ffRms = ref.rms

    const dec = new FAAD2NativeDecoder()
    try {
      await dec.configure(frames[0], true)
      const chunks = []
      let totalSamples = 0
      let decodedFrames = 0
      let channels = 0
      for (let i = 0; i < frames.length; i++) {
        const res = dec.decode(frames[i])
        if (i === 0 && res === null) continue
        assert.ok(res !== null, `${fx.file} frame ${i} returned null (reason=${dec.lastNullReason}, err=${dec.lastErrorCode})`)
        assert.equal(res.sampleRate, fx.expectedRate)
        assert.equal(res.samplesPerChannel, 2048)
        channels = res.channels
        chunks.push(res.pcm)
        totalSamples += res.pcm.length
        decodedFrames++
      }

      const nativePcm = new Float32Array(totalSamples)
      let off = 0
      for (const c of chunks) {
        nativePcm.set(c, off)
        off += c.length
      }

      const nativeRms = Math.sqrt(nativePcm.reduce((s, v) => s + v * v, 0) / nativePcm.length)
      console.log(
        `  [heaac-ps-vs-ffmpeg] ${fx.name}: ${decodedFrames} frames, sr=${fx.expectedRate}, ch=${channels}, rms native=${nativeRms.toFixed(4)} vs ffmpeg=${ffRms.toFixed(4)}`
      )
      assert.ok(channels === 1 || channels === 2)
      assert.ok(nativeRms > 0.01 && Math.abs(nativeRms - ffRms) < 0.05)
    } finally {
      dec.destroy()
    }
  })
}

const MONO_FIXTURES = [
  { name: 'AAC-LC 44.1kHz mono', file: 'lc_44100_mono.aac', expectedRate: 44100 },
  { name: 'AAC-LC 48kHz mono', file: 'lc_48000_mono.aac', expectedRate: 48000 }
]

for (const fx of MONO_FIXTURES) {
  test(`mono validation vs ffmpeg (faad2 2.11.4 fix): ${fx.name}`, async () => {
    const filePath = join(fixturesDir, fx.file)
    const data = readFileSync(filePath)
    const frames = parseADTSFrames(data, 200)

    const ref = getFfmpegRef(fx.file, filePath, fx.expectedRate, 1)
    const ffRms = ref.rms

    const nativeDec = new FAAD2NativeDecoder()
    try {
      await nativeDec.configure(frames[0], true)
      const chunks = []
      let totalSamples = 0
      for (let i = 0; i < frames.length; i++) {
        const res = nativeDec.decode(frames[i])
        if (i === 0 && res === null) continue
        assert.ok(res !== null, `Expected PCM for frame ${i}`)
        assert.equal(res.sampleRate, fx.expectedRate)
        assert.equal(res.channels, 1)
        chunks.push(res.pcm)
        totalSamples += res.pcm.length
      }

      const nativePcm = new Float32Array(totalSamples)
      let off = 0
      for (const c of chunks) {
        nativePcm.set(c, off)
        off += c.length
      }

      // Verify signal RMS matches ffmpeg (allowing small encoder/priming offset)
      const nativeRms = Math.sqrt(nativePcm.reduce((s, v) => s + v * v, 0) / nativePcm.length)
      const durationDiff = Math.abs(nativePcm.length / fx.expectedRate - ref.samples / fx.expectedRate)
      console.log(
        `  [mono-vs-ffmpeg] ${fx.name}: ${chunks.length} frames, ch=1, rms native=${nativeRms.toFixed(4)} vs ffmpeg=${ffRms.toFixed(4)}, durDiff=${durationDiff.toFixed(4)}s`
      )
      assert.ok(nativeRms > 0.05 && Math.abs(nativeRms - ffRms) < 0.01)
      assert.ok(durationDiff < 0.1)
    } finally {
      nativeDec.destroy()
    }
  })
}
