const path = require('node:path')
const nodeGypBuild = require('node-gyp-build')

module.exports = nodeGypBuild(path.join(__dirname, '..'))
