import assert from 'node:assert/strict'
import { randomBytes } from 'node:crypto'
import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import { createRequire } from 'node:module'
import FAAD2NativeDecoder, { getCapabilities, getVersion } from '../lib/index.mjs'

const require = createRequire(import.meta.url)
const binding = require('../lib/load.cjs')()

const __dirname = dirname(fileURLToPath(import.meta.url))
const lcFrames = (() => {
  const data = readFileSync(join(__dirname, 'fixtures', 'lc_44100_stereo.aac'))
  const frames = []
  let off = 0
  for (let i = 0; i < 6; i++) {
    const len = ((data[off + 3] & 0x03) << 11) | (data[off + 4] << 3) | ((data[off + 5] >> 5) & 0x07)
    frames.push(data.subarray(off, off + len))
    off += len
  }
  return frames
})()

test('metadata exports return valid version and capabilities', () => {
  assert.equal(getVersion(), '2.11.4')
  assert.ok(typeof getCapabilities() === 'number' && getCapabilities() > 0)
})

test('decodeInt16 clamps out-of-range, NaN, and Infinity before int16 cast', () => {
  const input = new Float32Array([1.5, -1.5, NaN, Infinity, -Infinity, 1.0, -1.0, 0.0, -0.0, 0.5, -0.5])
  const out = binding._float32ToInt16ForTest(input)
  assert.ok(out instanceof Int16Array)
  assert.deepEqual(
    Array.from(out),
    [32767, -32767, 0, 32767, -32767, 32767, -32767, 0, 0, 16383, -16383]
  )
})

test('lastNullReason, lastErrorCode, and lastErrorMessage distinguish priming, empty, error, destroyed, and ok', async () => {
  const dec = new FAAD2NativeDecoder()
  await dec.configure(lcFrames[0])
  assert.equal(dec.lastNullReason, 'none')
  assert.equal(dec.lastErrorCode, 0)
  assert.equal(dec.lastErrorMessage, null)

  // Empty input
  assert.equal(dec.decode(Buffer.alloc(0)), null)
  assert.equal(dec.lastNullReason, 'empty')
  assert.equal(dec.lastErrorCode, 0)
  assert.equal(dec.lastErrorMessage, null)

  // Priming frame (frame 0)
  assert.equal(dec.decode(lcFrames[0]), null)
  assert.equal(dec.lastNullReason, 'priming')
  assert.equal(dec.lastErrorCode, 0)
  assert.equal(dec.lastErrorMessage, null)

  // Valid frame resets reason to 'none'
  const ok = dec.decode(lcFrames[1])
  assert.ok(ok !== null)
  assert.equal(dec.lastNullReason, 'none')
  assert.equal(dec.lastErrorCode, 0)
  assert.equal(dec.lastErrorMessage, null)

  // Corrupted frame sets 'error' with code and message
  assert.equal(dec.decode(Buffer.from([0xff, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x11, 0x22])), null)
  assert.equal(dec.lastNullReason, 'error')
  assert.ok(dec.lastErrorCode > 0, `Expected error code > 0, got ${dec.lastErrorCode}`)
  assert.ok(typeof dec.lastErrorMessage === 'string' && dec.lastErrorMessage.length > 0)

  // destroy() sets 'destroyed'
  dec.destroy()
  assert.equal(dec.lastNullReason, 'destroyed')
  assert.equal(dec.lastErrorCode, 0)
  assert.equal(dec.lastErrorMessage, null)
})

test('decode before configure throws', async () => {
  const dec = new FAAD2NativeDecoder()
  await dec.ready
  assert.throws(() => dec.decode(lcFrames[0]), /not initialized/i)
  assert.throws(() => dec.decodeInt16(lcFrames[0]), /not initialized/i)
  assert.throws(() => dec.decodePlanar(lcFrames[0]), /not initialized/i)
  dec.destroy()
})

test('decode after reset/destroy throws and destroy is idempotent', async () => {
  const dec = new FAAD2NativeDecoder()
  await dec.configure(lcFrames[0])
  assert.equal(dec.initialized, true)
  dec.reset()
  assert.equal(dec.initialized, false)
  assert.throws(() => dec.decode(lcFrames[0]), /not initialized/i)

  await dec.configure(lcFrames[0])
  dec.destroy()
  dec.destroy()
  dec.free()
  assert.equal(dec.initialized, false)
  assert.throws(() => dec.decode(lcFrames[0]), /not initialized/i)
})

test('empty, truncated, and corrupted frames return null without crashing', async () => {
  const dec = new FAAD2NativeDecoder()
  await dec.configure(lcFrames[0])

  assert.equal(dec.decode(Buffer.alloc(0)), null)
  for (let len = 1; len <= 12; len++) {
    const sliced = lcFrames[0].subarray(0, len)
    const res = dec.decode(sliced)
    assert.ok(res === null || res.pcm instanceof Float32Array)
  }

  for (let i = 0; i < 200; i++) {
    const junk = randomBytes(Math.floor(Math.random() * 512) + 1)
    const res = dec.decode(junk)
    assert.ok(res === null || res.pcm instanceof Float32Array)
  }

  // Reconfiguring after arbitrary corrupted bytes must succeed and decode cleanly
  await dec.configure(lcFrames[0])
  dec.decode(lcFrames[0]) // priming frame
  const valid = dec.decode(lcFrames[1]) ?? dec.decode(lcFrames[2])
  assert.ok(valid !== null)
  assert.equal(valid.sampleRate, 44100)
  assert.equal(valid.channels, 2)
  dec.destroy()
})

test('reconfigure works with Uint8Array and ArrayBuffer inputs', async () => {
  const dec = new FAAD2NativeDecoder()
  const u8 = new Uint8Array(lcFrames[0])
  const u8Next = new Uint8Array(lcFrames[1])
  await dec.configure(u8)
  dec.decode(u8) // priming
  const r1 = dec.decode(u8Next)
  assert.ok(r1 !== null)

  const ab0 = lcFrames[0].buffer.slice(lcFrames[0].byteOffset, lcFrames[0].byteOffset + lcFrames[0].byteLength)
  const ab1 = lcFrames[1].buffer.slice(lcFrames[1].byteOffset, lcFrames[1].byteOffset + lcFrames[1].byteLength)
  await dec.configure(ab0)
  dec.decode(ab0) // priming
  const r2 = dec.decode(ab1)
  assert.ok(r2 !== null)
  assert.deepEqual(r1.pcm, r2.pcm)
  dec.destroy()
})

function parseAllFrames(fileName) {
  const data = readFileSync(join(__dirname, 'fixtures', fileName))
  const frames = []
  let off = 0
  while (off + 7 <= data.length) {
    if (((data[off] << 4) | (data[off + 1] >> 4)) !== 0xfff) break
    const len = ((data[off + 3] & 0x03) << 11) | (data[off + 4] << 3) | ((data[off + 5] >> 5) & 0x07)
    if (len < 7 || off + len > data.length) break
    frames.push(data.subarray(off, off + len))
    off += len
  }
  return frames
}

test('isolation: mono, corrupted, and truncated inputs do not affect existing or new stereo decoders', async () => {
  const stereoFrames = parseAllFrames('lc_44100_stereo.aac').slice(0, 22)
  const monoFrames = parseAllFrames('lc_44100_mono.aac')

  // Reference run on clean stereo decoder
  const refDec = new FAAD2NativeDecoder()
  await refDec.configure(stereoFrames[0])
  const refPcm = stereoFrames.map((f) => refDec.decode(f)?.pcm ?? null)
  refDec.destroy()

  // Open stereoBefore and decode frames 0..5
  const stereoBefore = new FAAD2NativeDecoder()
  await stereoBefore.configure(stereoFrames[0])
  for (let i = 0; i <= 5; i++) {
    const r = stereoBefore.decode(stereoFrames[i])
    assert.deepEqual(r?.pcm ?? null, refPcm[i], `stereoBefore frame ${i} mismatch before interference`)
  }

  // Interference: decode mono (full stream), corrupted, and truncated
  const monoDec = new FAAD2NativeDecoder()
  await monoDec.configure(monoFrames[0])
  for (const f of monoFrames) {
    const r = monoDec.decode(f)
    if (r) assert.equal(r.channels, 1)
  }
  monoDec.destroy()

  const badDec = new FAAD2NativeDecoder()
  await badDec.configure(stereoFrames[0])
  for (let len = 0; len <= 12; len++) badDec.decode(stereoFrames[0].subarray(0, len))
  for (let i = 0; i < 200; i++) badDec.decode(randomBytes(Math.floor(Math.random() * 512) + 1))
  badDec.destroy()

  // Verify stereoBefore continues bit-exact for frames 6..21
  for (let i = 6; i < stereoFrames.length; i++) {
    const r = stereoBefore.decode(stereoFrames[i])
    assert.deepEqual(r?.pcm ?? null, refPcm[i], `stereoBefore frame ${i} corrupted after interference`)
  }
  stereoBefore.destroy()

  // Verify a brand-new stereoAfter is bit-exact for frames 0..21
  const stereoAfter = new FAAD2NativeDecoder()
  await stereoAfter.configure(stereoFrames[0])
  for (let i = 0; i < stereoFrames.length; i++) {
    const r = stereoAfter.decode(stereoFrames[i])
    assert.deepEqual(r?.pcm ?? null, refPcm[i], `stereoAfter frame ${i} corrupted after interference`)
  }
  stereoAfter.destroy()
})
