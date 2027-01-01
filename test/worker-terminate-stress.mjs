import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'
import { Worker } from 'node:worker_threads'
import FAAD2NodeDecoder from '../lib/index.mjs'

const __dirname = dirname(fileURLToPath(import.meta.url))
const moduleUrl = new URL('../lib/index.mjs', import.meta.url).href
const heFixture = join(__dirname, 'fixtures', 'heaac_lab.aac')
const lcFixture = join(__dirname, 'fixtures', 'lc_44100_stereo.aac')
const iterations = Math.max(1, Number(process.env.FAAD2_TERMINATE_ITERS) || 100)

const workerCode = `
  import { readFileSync } from 'node:fs';
  import { parentPort, workerData } from 'node:worker_threads';
  import FAAD2NodeDecoder from ${JSON.stringify(moduleUrl)};

  const d = readFileSync(workerData.file);
  const frames = [];
  let off = 0;
  while (off + 7 <= d.length && frames.length < 40) {
    if (((d[off] << 4) | (d[off + 1] >> 4)) !== 0xfff) break;
    const len = ((d[off + 3] & 3) << 11) | (d[off + 4] << 3) | ((d[off + 5] >> 5) & 7);
    if (len < 7 || off + len > d.length) break;
    frames.push(d.subarray(off, off + len));
    off += len;
  }

  const dec = new FAAD2NodeDecoder();
  await dec.configure(frames[0]);
  for (let i = 0; i < 20; i++) {
    dec.decodeAsync(frames);
  }
  parentPort.postMessage('in_flight');
  // Keep queuing while waiting to be terminated
  for (let i = 0; i < 20; i++) {
    dec.decodeAsync(frames);
  }
`

const mainData = readFileSync(lcFixture)
const mainFrames = []
let off = 0
while (off + 7 <= mainData.length && mainFrames.length < 10) {
  const len = ((mainData[off + 3] & 3) << 11) | (mainData[off + 4] << 3) | ((mainData[off + 5] >> 5) & 7)
  mainFrames.push(mainData.subarray(off, off + len))
  off += len
}

const mainDec = new FAAD2NodeDecoder()
await mainDec.configure(mainFrames[0])

for (let i = 0; i < iterations; i++) {
  const w = new Worker(workerCode, {
    eval: true,
    workerData: { file: heFixture }
  })
  await new Promise((resolve, reject) => {
    w.once('message', resolve)
    w.once('error', reject)
  })
  await w.terminate()

  if (i % 25 === 0 || i === iterations - 1) {
    const res = await mainDec.decodeAsync(mainFrames.slice(0, 4))
    assert.equal(res.length, 4)
  }
}

mainDec.destroy()
console.log(`worker.terminate() stress PASSED (${iterations} iterations)`)
