import { createRequire } from 'node:module'
import { dirname, join } from 'node:path'
import { fileURLToPath } from 'node:url'

const __dirname = dirname(fileURLToPath(import.meta.url))
const require = createRequire(import.meta.url)
const nodeGypBuild = require('node-gyp-build')

export default nodeGypBuild(join(__dirname, '..'))
