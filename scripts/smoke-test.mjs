import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import FAAD2NodeDecoder, { getCapabilities, getVersion } from '@ecliptia/faad2-native'

const fixturesDir = process.argv[2]
assert.ok(fixturesDir, 'Pass fixtures directory as argv[2]')
assert.equal(getVersion(), '2.11.4')
assert.ok(getCapabilities() > 0)

function parseFrames(file, max = 20) {
  const d = readFileSync(join(fixturesDir, file))
  const out = []
  let off = 0
  while (off + 7 <= d.length && out.length < max) {
    if (((d[off] << 4) | (d[off + 1] >> 4)) !== 0xfff) break
    const len = ((d[off + 3] & 0x03) << 11) | (d[off + 4] << 3) | ((d[off + 5] >> 5) & 0x07)
    if (len < 7 || off + len > d.length) break
    out.push(d.subarray(off, off + len))
    off += len
  }
  return out
}

for (const fx of [
  { file: 'lc_44100_stereo.aac', sr: 44100, ch: 2, spc: 1024 },
  { file: 'heaac_lab.aac', sr: 44100, ch: 2, spc: 2048 },
  { file: 'heaac_v2_44100_stereo.aac', sr: 44100, ch: 2, spc: 2048 }
]) {
  const frames = parseFrames(fx.file, 16)
  assert.ok(frames.length >= 10, `Not enough frames in ${fx.file}`)

  const syncDec = new FAAD2NodeDecoder()
  const asyncDec = new FAAD2NodeDecoder()
  await syncDec.configure(frames[0])
  await asyncDec.configure(frames[0])

  const syncOut = frames.map((f) => syncDec.decode(f))
  const asyncOut = await asyncDec.decodeAsync(frames)
  syncDec.destroy()
  asyncDec.destroy()

  assert.equal(syncOut[0], null)
  assert.equal(asyncOut[0], null)
  assert.equal(syncOut.length, asyncOut.length)

  for (let i = 1; i < syncOut.length; i++) {
    assert.ok(syncOut[i] !== null, `${fx.file} frame ${i} sync null`)
    assert.equal(syncOut[i].sampleRate, fx.sr)
    assert.equal(syncOut[i].channels, fx.ch)
    assert.equal(syncOut[i].samplesPerChannel, fx.spc)
    assert.deepEqual(asyncOut[i], syncOut[i], `${fx.file} frame ${i} async != sync`)
  }
}

console.log(`SMOKE_TEST_OK node=${process.version} platform=${process.platform} arch=${process.arch}`)
