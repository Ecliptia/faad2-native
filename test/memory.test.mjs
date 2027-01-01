import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'
import FAAD2NodeDecoder from '../lib/index.mjs'

const __dirname = dirname(fileURLToPath(import.meta.url))
const data = readFileSync(join(__dirname, 'fixtures', 'lc_44100_stereo.aac'))
const frames = []
let off = 0
for (let i = 0; i < 6; i++) {
  const len = ((data[off + 3] & 3) << 11) | (data[off + 4] << 3) | ((data[off + 5] >> 5) & 7)
  frames.push(data.subarray(off, off + len))
  off += len
}

if (typeof global.gc !== 'function') {
  console.error('Run with node --expose-gc test/memory.test.mjs')
  process.exit(1)
}

async function runCycle(count, callDestroy) {
  for (let i = 0; i < count; i++) {
    const dec = new FAAD2NodeDecoder()
    await dec.configure(frames[0])
    dec.decode(frames[0])
    const r = dec.decode(frames[1])
    if (!r) throw new Error('Expected decoded frame')
    if (callDestroy) dec.destroy()
    if (i > 0 && i % 500 === 0) global.gc()
  }
  global.gc()
  await new Promise((r) => setTimeout(r, 50))
  global.gc()
  return process.memoryUsage()
}

// Warm-up
await runCycle(200, true)
const base = process.memoryUsage()

const afterDestroy = await runCycle(2000, true)
const afterGcOnly = await runCycle(2000, false)

const mb = (bytes) => (bytes / (1024 * 1024)).toFixed(2)
const deltaDestroy = (afterDestroy.rss - base.rss) / (1024 * 1024)
const deltaGc = (afterGcOnly.rss - afterDestroy.rss) / (1024 * 1024)

console.log(`Baseline RSS: ${mb(base.rss)} MB, Heap: ${mb(base.heapUsed)} MB`)
console.log(`After 2000 w/ destroy(): RSS ${mb(afterDestroy.rss)} MB (delta ${deltaDestroy.toFixed(2)} MB)`)
console.log(`After 2000 w/o destroy() (GC finalizer): RSS ${mb(afterGcOnly.rss)} MB (delta ${deltaGc.toFixed(2)} MB)`)

// 2000 decoders with internal buffers would leak hundreds of MB if NeAACDecClose wasn't called
assert.ok(deltaDestroy < 40, `RSS grew too much with destroy(): ${deltaDestroy.toFixed(2)} MB`)
assert.ok(deltaGc < 40, `RSS grew too much without destroy(): ${deltaGc.toFixed(2)} MB`)
console.log('Memory stability check PASSED')
