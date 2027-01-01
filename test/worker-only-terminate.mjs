import assert from 'node:assert/strict'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'
import { Worker } from 'node:worker_threads'

// Main thread intentionally does NOT import the native addon.
// The addon is loaded ONLY inside worker_threads, then terminated mid-flight 100x.
const __dirname = dirname(fileURLToPath(import.meta.url))
const moduleUrl = new URL('../lib/index.mjs', import.meta.url).href
const heFixture = join(__dirname, 'fixtures', 'heaac_lab.aac')
const lcFixture = join(__dirname, 'fixtures', 'lc_44100_stereo.aac')
const iterations = Math.max(1, Number(process.env.FAAD2_TERMINATE_ITERS) || 100)

const victimCode = `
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
  for (let i = 0; i < 20; i++) {
    dec.decodeAsync(frames);
  }
`

const verifyCode = `
  import { readFileSync } from 'node:fs';
  import { parentPort, workerData } from 'node:worker_threads';
  import FAAD2NodeDecoder from ${JSON.stringify(moduleUrl)};

  const d = readFileSync(workerData.file);
  const frames = [];
  let off = 0;
  while (off + 7 <= d.length && frames.length < 16) {
    if (((d[off] << 4) | (d[off + 1] >> 4)) !== 0xfff) break;
    const len = ((d[off + 3] & 3) << 11) | (d[off + 4] << 3) | ((d[off + 5] >> 5) & 7);
    if (len < 7 || off + len > d.length) break;
    frames.push(d.subarray(off, off + len));
    off += len;
  }

  const dec = new FAAD2NodeDecoder();
  await dec.configure(frames[0]);
  const out = await dec.decodeAsync(frames);
  dec.destroy();
  parentPort.postMessage({
    decodedCount: out.filter(Boolean).length,
    sampleRate: out.find(Boolean)?.sampleRate ?? 0,
    channels: out.find(Boolean)?.channels ?? 0
  });
`

for (let i = 0; i < iterations; i++) {
  const w = new Worker(victimCode, {
    eval: true,
    workerData: { file: heFixture }
  })
  await new Promise((resolve, reject) => {
    w.once('message', resolve)
    w.once('error', reject)
  })
  await w.terminate()
}

const finalResult = await new Promise((resolve, reject) => {
  const w = new Worker(verifyCode, {
    eval: true,
    workerData: { file: lcFixture }
  })
  w.on('message', resolve)
  w.on('error', reject)
  w.on('exit', (code) => {
    if (code !== 0) reject(new Error(`Final verify worker exited with code ${code}`))
  })
})

assert.equal(finalResult.decodedCount, 15)
assert.equal(finalResult.sampleRate, 44100)
assert.equal(finalResult.channels, 2)
console.log(`worker-only terminate() stress PASSED (${iterations} iterations)`)
