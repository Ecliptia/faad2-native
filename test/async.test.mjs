import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import FAAD2NodeDecoder, { configureThreadPool } from '../lib/index.mjs'

const __dirname = dirname(fileURLToPath(import.meta.url))
const fixturesDir = join(__dirname, 'fixtures')

function parseADTSFrames(fileName, maxFrames = 60) {
  const data = readFileSync(join(fixturesDir, fileName))
  const frames = []
  let off = 0
  while (off + 7 <= data.length && frames.length < maxFrames) {
    if (((data[off] << 4) | (data[off + 1] >> 4)) !== 0xfff) break
    const len = ((data[off + 3] & 0x03) << 11) | (data[off + 4] << 3) | ((data[off + 5] >> 5) & 0x07)
    if (len < 7 || off + len > data.length) break
    frames.push(data.subarray(off, off + len))
    off += len
  }
  return frames
}

test('decodeAsync single frame matches decode bit-exact (float32, int16, planar)', async () => {
  configureThreadPool({ threads: 4 })
  const frames = parseADTSFrames('lc_44100_stereo.aac', 25)

  for (const mode of ['float32', 'int16', 'planar']) {
    const syncDec = new FAAD2NodeDecoder()
    const asyncDec = new FAAD2NodeDecoder()
    await syncDec.configure(frames[0])
    await asyncDec.configure(frames[0])

    for (let i = 0; i < frames.length; i++) {
      const s =
        mode === 'float32'
          ? syncDec.decode(frames[i])
          : mode === 'int16'
            ? syncDec.decodeInt16(frames[i])
            : syncDec.decodePlanar(frames[i])
      const a = await asyncDec.decodeAsync(frames[i], { format: mode })
      assert.deepEqual(a, s, `Mode ${mode} frame ${i} mismatch`)
    }

    syncDec.destroy()
    asyncDec.destroy()
  }
})

test('decodeAsync batch preserves FIFO order and matches decode bit-exact', async () => {
  const frames = parseADTSFrames('heaac_lab.aac', 40)

  const syncDec = new FAAD2NodeDecoder()
  const asyncDec = new FAAD2NodeDecoder()
  await syncDec.configure(frames[0])
  await asyncDec.configure(frames[0])

  const expected = frames.map((f) => syncDec.decode(f))
  const actual = await asyncDec.decodeAsync(frames)
  assert.equal(actual.length, expected.length)
  for (let i = 0; i < frames.length; i++) {
    assert.deepEqual(actual[i], expected[i], `Batch frame ${i} mismatch`)
  }

  // Verify multiple queued calls on same decoder remain FIFO-ordered
  const syncDec2 = new FAAD2NodeDecoder()
  const asyncDec2 = new FAAD2NodeDecoder()
  await syncDec2.configure(frames[0])
  await asyncDec2.configure(frames[0])

  const expected2 = frames.map((f) => syncDec2.decode(f))
  const promises = frames.map((f) => asyncDec2.decodeAsync(f))
  const actual2 = await Promise.all(promises)
  for (let i = 0; i < frames.length; i++) {
    assert.deepEqual(actual2[i], expected2[i], `Queued FIFO frame ${i} mismatch`)
  }

  syncDec.destroy()
  asyncDec.destroy()
  syncDec2.destroy()
  asyncDec2.destroy()
})

test('multiple decoders run in parallel with distinct results', async () => {
  const lc = parseADTSFrames('lc_44100_stereo.aac', 30)
  const he = parseADTSFrames('heaac_lab.aac', 30)

  const decoders = Array.from({ length: 8 }, () => new FAAD2NodeDecoder())
  await Promise.all(decoders.map((d, idx) => d.configure(idx % 2 === 0 ? lc[0] : he[0])))

  const results = await Promise.all(
    decoders.map((d, idx) => d.decodeAsync(idx % 2 === 0 ? lc : he))
  )

  for (let idx = 0; idx < decoders.length; idx++) {
    const arr = results[idx]
    assert.equal(arr[0], null) // priming
    assert.equal(arr[1].sampleRate, 44100)
    assert.equal(arr[1].channels, 2)
    assert.equal(arr[1].samplesPerChannel, idx % 2 === 0 ? 1024 : 2048)
    decoders[idx].destroy()
  }
})

test('sync methods throw explicitly while async decode is in progress', async () => {
  const frames = parseADTSFrames('heaac_lab.aac', 30)
  const dec = new FAAD2NodeDecoder()
  await dec.configure(frames[0])

  const p = dec.decodeAsync(frames)
  assert.throws(() => dec.decode(frames[0]), /async decode is in progress/i)
  assert.throws(() => dec.decodeInt16(frames[0]), /async decode is in progress/i)
  assert.throws(() => dec.decodePlanar(frames[0]), /async decode is in progress/i)
  assert.throws(() => dec.reset(), /async decode is in progress/i)
  await assert.rejects(() => dec.configure(frames[0]), /async decode is in progress/i)

  const res = await p
  assert.equal(res.length, frames.length)
  // After async finishes, sync must work again
  const syncAfter = dec.decode(frames[1])
  assert.ok(syncAfter !== null)
  dec.destroy()
})

test('destroy() during queued and in-flight jobs resolves with null (never rejects)', async () => {
  const frames = parseADTSFrames('heaac_lab.aac', 25)
  const dec = new FAAD2NodeDecoder()
  await dec.configure(frames[0])

  const unhandled = []
  const onUnhandled = (err) => unhandled.push(err)
  process.on('unhandledRejection', onUnhandled)

  try {
    const singlePromises = Array.from({ length: 12 }, (_, i) => dec.decodeAsync(frames[i % frames.length]))
    const batchPromise = dec.decodeAsync(frames.slice(0, 6))
    dec.destroy()

    const singles = await Promise.all(singlePromises)
    const batch = await batchPromise

    for (const item of singles) {
      assert.ok(item === null || item.pcm instanceof Float32Array)
    }
    assert.equal(batch.length, 6)
    for (const item of batch) {
      assert.equal(item, null)
    }
    assert.equal(unhandled.length, 0)
    assert.equal(dec.lastNullReason, 'destroyed')
  } finally {
    process.off('unhandledRejection', onUnhandled)
  }
})

test('backpressure: exceeding maxQueueSize throws explicit error', async () => {
  const frames = parseADTSFrames('lc_44100_stereo.aac', 10)
  const dec = new FAAD2NodeDecoder({ maxQueueSize: 4 })
  await dec.configure(frames[0])

  const pending = []
  let threw = false
  for (let i = 0; i < 20; i++) {
    try {
      pending.push(dec.decodeAsync(frames[i % frames.length]))
    } catch (err) {
      assert.match(err.message, /queue limit/i)
      threw = true
      break
    }
  }
  assert.equal(threw, true, 'Expected queue limit backpressure error')
  await Promise.all(pending)
  dec.destroy()
})

test('idle decoder does not keep Node.js process alive; pending job does', () => {
  const scriptPath = join(__dirname, '..', 'lib', 'index.mjs')
  const fixturePath = join(fixturesDir, 'lc_44100_stereo.aac')
  const code = `
    import { readFileSync } from 'node:fs';
    import FAAD2NodeDecoder from ${JSON.stringify(new URL(`file:///${scriptPath.replace(/\\/g, '/')}`).href)};
    const d = readFileSync(${JSON.stringify(fixturePath)});
    const l0 = ((d[3]&3)<<11)|(d[4]<<3)|((d[5]>>5)&7);
    const l1 = ((d[l0+3]&3)<<11)|(d[l0+4]<<3)|((d[l0+5]>>5)&7);
    const dec = new FAAD2NodeDecoder();
    await dec.configure(d.subarray(0, l0));
    await dec.decodeAsync(d.subarray(0, l0));
    const r = await dec.decodeAsync(d.subarray(l0, l0 + l1));
    if (!r || r.sampleRate !== 44100) process.exit(2);
    // Intentionally do NOT call destroy() or process.exit()
    console.log('DONE_OK');
  `
  const proc = spawnSync(process.execPath, ['--input-type=module', '-e', code], {
    timeout: 8000,
    encoding: 'utf8'
  })
  assert.equal(proc.status, 0, `Subprocess failed or hung: ${proc.stderr}`)
  assert.match(proc.stdout, /DONE_OK/)
})

test('decodeAsync includeStatus reports accurate per-frame reason in queued calls and batches', async () => {
  const frames = parseADTSFrames('lc_44100_stereo.aac', 5)
  const corrupted = Buffer.from([0xff, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x11, 0x22])
  const sequence = [frames[0], frames[1], corrupted, frames[2]]

  // Queued individually without await
  const dec1 = new FAAD2NodeDecoder()
  await dec1.configure(frames[0])
  const queued = sequence.map((f) => dec1.decodeAsync(f, { includeStatus: true }))
  const qRes = await Promise.all(queued)
  dec1.destroy()

  assert.equal(qRes[0].result, null)
  assert.equal(qRes[0].reason, 'priming')
  assert.equal(qRes[0].errorCode, 0)
  assert.equal(qRes[0].errorMessage, null)

  assert.ok(qRes[1].result !== null)
  assert.equal(qRes[1].reason, 'none')
  assert.equal(qRes[1].errorCode, 0)

  assert.equal(qRes[2].result, null)
  assert.equal(qRes[2].reason, 'error')
  assert.ok(qRes[2].errorCode > 0)
  assert.ok(typeof qRes[2].errorMessage === 'string' && qRes[2].errorMessage.length > 0)

  assert.ok(qRes[3].result !== null)
  assert.equal(qRes[3].reason, 'none')
  assert.equal(qRes[3].errorCode, 0)

  // Batch call with same sequence
  const dec2 = new FAAD2NodeDecoder()
  await dec2.configure(frames[0])
  const bRes = await dec2.decodeAsync(sequence, { includeStatus: true })
  dec2.destroy()

  assert.equal(bRes.length, 4)
  assert.deepEqual(
    bRes.map((x) => x.reason),
    ['priming', 'none', 'error', 'none']
  )
  assert.equal(bRes[0].result, null)
  assert.ok(bRes[1].result !== null)
  assert.equal(bRes[2].result, null)
  assert.ok(bRes[2].errorCode > 0)
  assert.ok(typeof bRes[2].errorMessage === 'string' && bRes[2].errorMessage.length > 0)
  assert.ok(bRes[3].result !== null)
})
