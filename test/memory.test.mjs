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
  const len = ((data[off + 3] & 0x03) << 11) | (data[off + 4] << 3) | ((data[off + 5] >> 5) & 0x07)
  frames.push(data.subarray(off, off + len))
  off += len
}

if (typeof global.gc !== 'function') {
  console.error('Run with node --expose-gc test/memory.test.mjs')
  process.exit(1)
}

const mb = (bytes) => bytes / (1024 * 1024)

async function runCycle(count, callDestroy) {
  for (let i = 0; i < count; i++) {
    const dec = new FAAD2NodeDecoder()
    await dec.configure(frames[0])
    dec.decode(frames[0])
    const r = dec.decode(frames[1])
    if (!r) throw new Error('Expected decoded frame')
    if (callDestroy) dec.destroy()
    if (i > 0 && i % 200 === 0) global.gc()
  }
  global.gc()
  await new Promise((r) => setTimeout(r, 50))
  global.gc()
  return process.memoryUsage()
}

// Measure stabilization across consecutive rounds instead of a fixed delta from cold start.
// On Linux glibc, malloc arenas expand during warm-up and then plateau stably.
await runCycle(1000, true)
const destroyRounds = []
for (let round = 1; round <= 4; round++) {
  const mem = await runCycle(1500, true)
  destroyRounds.push(mb(mem.rss))
}
const destroyGrowth = destroyRounds[destroyRounds.length - 1] - destroyRounds[0]
console.log(
  `With destroy() rounds RSS (MB): ${destroyRounds.map((v) => v.toFixed(2)).join(' -> ')} (growth ${destroyGrowth.toFixed(2)} MB)`
)
assert.ok(destroyGrowth < 15, `RSS kept growing with destroy(): ${destroyGrowth.toFixed(2)} MB`)

await runCycle(1000, false)
const gcRounds = []
for (let round = 1; round <= 4; round++) {
  const mem = await runCycle(1500, false)
  gcRounds.push(mb(mem.rss))
}
const gcGrowth = gcRounds[gcRounds.length - 1] - gcRounds[0]
console.log(
  `Without destroy() (GC finalizer) rounds RSS (MB): ${gcRounds.map((v) => v.toFixed(2)).join(' -> ')} (growth ${gcGrowth.toFixed(2)} MB)`
)
assert.ok(gcGrowth < 15, `RSS kept growing without destroy(): ${gcGrowth.toFixed(2)} MB`)

console.log('Memory stabilization check PASSED')
