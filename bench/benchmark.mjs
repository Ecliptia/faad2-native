import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { monitorEventLoopDelay, performance } from 'node:perf_hooks'
import { fileURLToPath } from 'node:url'
import FAAD2NativeDecoder, { configureThreadPool } from '../lib/index.mjs'
import FAAD2WasmDecoder from '../test/reference-wasm/faad2_node_decoder.js'

const __dirname = dirname(fileURLToPath(import.meta.url))
const fixturesDir = join(__dirname, '..', 'test', 'fixtures')

function parseAllFrames(file) {
  const d = readFileSync(join(fixturesDir, file))
  const out = []
  let off = 0
  while (off + 7 <= d.length) {
    if (((d[off] << 4) | (d[off + 1] >> 4)) !== 0xfff) break
    const len = ((d[off + 3] & 3) << 11) | (d[off + 4] << 3) | ((d[off + 5] >> 5) & 7)
    if (len < 7 || off + len > d.length) break
    out.push(d.subarray(off, off + len))
    off += len
  }
  return out
}

async function measure(label, fn) {
  const h = monitorEventLoopDelay({ resolution: 1 })
  h.enable()
  const memBefore = process.memoryUsage().rss
  const t0 = performance.now()
  const totalFrames = await fn()
  const elapsedMs = performance.now() - t0
  h.disable()
  const memAfter = process.memoryUsage().rss
  const usPerFrame = (elapsedMs * 1000) / totalFrames
  const fps = totalFrames / (elapsedMs / 1000)
  console.log(
    `${label.padEnd(28)} | ${totalFrames} frames | ${elapsedMs.toFixed(1).padStart(7)} ms | ${usPerFrame.toFixed(1).padStart(6)} us/f | ${fps.toFixed(0).padStart(6)} f/s | EL p99=${(h.percentile(99) / 1e6).toFixed(2)}ms max=${(h.max / 1e6).toFixed(2)}ms | dRSS=${((memAfter - memBefore) / (1024 * 1024)).toFixed(2)}MB`
  )
}

const frames = parseAllFrames('heaac_lab.aac').slice(0, 600)
console.log(`Benchmarking HE-AAC v1 (${frames.length} frames, 44.1 kHz stereo)\n`)
configureThreadPool({ threads: 4 })

await measure('WASM sync (2.11.2)', async () => {
  const dec = new FAAD2WasmDecoder()
  await dec.configure(frames[0])
  for (const f of frames) dec.decode(f)
  dec.destroy()
  return frames.length
})

await measure('Native sync (2.11.4)', async () => {
  const dec = new FAAD2NativeDecoder()
  await dec.configure(frames[0])
  for (const f of frames) dec.decode(f)
  dec.destroy()
  return frames.length
})

await measure('Native async batch (1 dec)', async () => {
  const dec = new FAAD2NativeDecoder()
  await dec.configure(frames[0])
  const chunk = 20
  const jobs = []
  for (let i = 0; i < frames.length; i += chunk) {
    jobs.push(dec.decodeAsync(frames.slice(i, i + chunk)))
  }
  await Promise.all(jobs)
  dec.destroy()
  return frames.length
})

await measure('Native async (4 decoders)', async () => {
  const decs = Array.from({ length: 4 }, () => new FAAD2NativeDecoder())
  await Promise.all(decs.map((d) => d.configure(frames[0])))
  await Promise.all(decs.map((d) => d.decodeAsync(frames)))
  for (const d of decs) d.destroy()
  return frames.length * decs.length
})
