import { existsSync, readFileSync, writeFileSync } from 'node:fs'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'

const __dirname = dirname(fileURLToPath(import.meta.url))
const rootDir = join(__dirname, '..')
const templatePath = join(rootDir, 'faad2', 'include', 'faad.h.in')
const outputPath = join(rootDir, 'faad2', 'include', 'faad.h')
const FAAD2_VERSION = '2.11.4'

if (!existsSync(templatePath)) {
  throw new Error(`Missing FAAD2 header template: ${templatePath}`)
}

const template = readFileSync(templatePath, 'utf8')
const nextContent = template.replace(/@VERSION@/g, FAAD2_VERSION)

if (existsSync(outputPath)) {
  const currentContent = readFileSync(outputPath, 'utf8')
  if (currentContent === nextContent) {
    process.exit(0)
  }
}

writeFileSync(outputPath, nextContent, 'utf8')
console.log(`Generated ${outputPath} for FAAD2 ${FAAD2_VERSION}`)
