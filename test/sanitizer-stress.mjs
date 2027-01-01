import { randomBytes } from 'node:crypto'
import { readFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'
import FAAD2NodeDecoder, { configureThreadPool } from '../lib/index.mjs'

const __dirname = dirname(fileURLToPath(import.meta.url))
const fixturesDir = join(__dirname, 'fixtures')

function parseFrames(file, max = 40) {
  const d = readFileSync(join(fixturesDir, file))
  const out = []
  let off = 0
  while (off + 7 <= d.length && out.length < max) {
    if (((d[off] << 4) | (d[off + 1] >> 4)) !== 0xfff) break
    const len = ((d[off + 3] & 3) << 11) | (d[off + 4] << 3) | ((d[off + 5] >> 5) & 7)
    if (len < 7 || off + len > d.length) break
    out.push(d.subarray(off, off + len))
    off += len
  }
  return out
}

configureThreadPool({ threads: 4 })

const stereo = parseFrames('lc_44100_stereo.aac', 30)
const mono = parseFrames('lc_44100_mono.aac', 30)
const heaac = parseFrames('heaac_lab.aac', 30)

// 1. Concurrent create/decode/destroy across many decoders including mono and corrupted inputs
const tasks = []
for (let i = 0; i < 64; i++) {
  tasks.push((async () => {
    const frames = i % 3 === 0 ? stereo : i % 3 === 1 ? mono : heaac
    const dec = new FAAD2NodeDecoder()
    await dec.configure(frames[0])
    const p1 = dec.decodeAsync(frames.slice(0, 10))
    const p2 = dec.decodeAsync(frames.slice(10, 20), { format: i % 2 === 0 ? 'int16' : 'planar' })
    const p3 = dec.decodeAsync(randomBytes(128))
    if (i % 4 === 0) {
      dec.destroy() // mid-flight destroy stress
    }
    await Promise.all([p1, p2, p3])
    dec.destroy()
  })())
}
await Promise.all(tasks)

// 2. Sync mono stress (to verify ASan catches any memory error in faad2 2.11.4 mono path)
for (let i = 0; i < 16; i++) {
  const dec = new FAAD2NodeDecoder()
  await dec.configure(mono[0])
  for (const f of mono) dec.decode(f)
  dec.destroy()
}

console.log('Sanitizer stress PASSED')
