import assert from 'node:assert/strict'
import { dirname, join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import { Worker } from 'node:worker_threads'
import FAAD2NodeDecoder from '../lib/index.mjs'
import { readFileSync } from 'node:fs'

const __dirname = dirname(fileURLToPath(import.meta.url))
const moduleUrl = new URL('../lib/index.mjs', import.meta.url).href
const heFixture = join(__dirname, 'fixtures', 'heaac_lab.aac')
const lcFixture = join(__dirname, 'fixtures', 'lc_44100_stereo.aac')

const workerCode = `
  import { readFileSync } from 'node:fs';
  import { parentPort, workerData } from 'node:worker_threads';
  import FAAD2NodeDecoder from ${JSON.stringify(moduleUrl)};

  const d = readFileSync(workerData.file);
  const frames = [];
  let off = 0;
  while (off + 7 <= d.length && frames.length < workerData.count) {
    if (((d[off]<<4)|(d[off+1]>>4)) !== 0xfff) break;
    const len = ((d[off+3]&3)<<11)|(d[off+4]<<3)|((d[off+5]>>5)&7);
    if (len < 7 || off + len > d.length) break;
    frames.push(d.subarray(off, off + len));
    off += len;
  }

  const dec = new FAAD2NodeDecoder();
  await dec.configure(frames[0]);

  if (workerData.mode === 'loop') {
    for (let round = 0; round < 50; round++) {
      dec.decodeAsync(frames);
      if (round === 0) parentPort.postMessage({ ready: true });
    }
    parentPort.postMessage({ done: true });
  } else {
    const out = await dec.decodeAsync(frames);
    dec.destroy();
    parentPort.postMessage({
      done: true,
      decodedCount: out.filter(Boolean).length,
      sampleRate: out.find(Boolean)?.sampleRate ?? 0
    });
  }
`

test('worker_threads: parallel decodeAsync across multiple environments', async () => {
  const workers = Array.from({ length: 4 }, (_, i) => {
    return new Promise((resolve, reject) => {
      const w = new Worker(workerCode, {
        eval: true,
        workerData: {
          file: i % 2 === 0 ? lcFixture : heFixture,
          count: 40,
          mode: 'normal'
        }
      })
      w.on('message', resolve)
      w.on('error', reject)
      w.on('exit', (code) => {
        if (code !== 0) reject(new Error(`Worker exited with ${code}`))
      })
    })
  })

  const results = await Promise.all(workers)
  for (const r of results) {
    assert.equal(r.done, true)
    assert.equal(r.decodedCount, 39)
    assert.equal(r.sampleRate, 44100)
  }
})

test('worker_threads: terminating a worker mid-flight does not crash process or other envs', async () => {
  // Start a normal main-thread decoder to ensure pool stays alive after worker termination
  const mainData = readFileSync(lcFixture)
  const mainFrames = []
  let off = 0
  while (off + 7 <= mainData.length && mainFrames.length < 30) {
    const len = ((mainData[off + 3] & 3) << 11) | (mainData[off + 4] << 3) | ((mainData[off + 5] >> 5) & 7)
    mainFrames.push(mainData.subarray(off, off + len))
    off += len
  }
  const mainDec = new FAAD2NodeDecoder()
  await mainDec.configure(mainFrames[0])

  const victim = new Worker(workerCode, {
    eval: true,
    workerData: { file: heFixture, count: 60, mode: 'loop' }
  })

  await new Promise((resolve, reject) => {
    victim.once('message', resolve)
    victim.once('error', reject)
  })
  // Terminate victim while dozens of batch decode jobs are queued/in-flight
  await victim.terminate()

  // Main thread + new worker must continue decoding cleanly
  const mainOut = await mainDec.decodeAsync(mainFrames)
  assert.equal(mainOut.filter(Boolean).length, 29)
  mainDec.destroy()

  const survivor = await new Promise((resolve, reject) => {
    const w = new Worker(workerCode, {
      eval: true,
      workerData: { file: heFixture, count: 25, mode: 'normal' }
    })
    w.on('message', resolve)
    w.on('error', reject)
  })
  assert.equal(survivor.decodedCount, 24)
  assert.equal(survivor.sampleRate, 44100)
})
