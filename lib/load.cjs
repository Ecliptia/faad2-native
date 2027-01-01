const path = require('node:path')

function isMusl() {
  if (process.platform !== 'linux') return false
  try {
    process.report.excludeNetwork = true
    const report = process.report.getReport()
    return !(report && report.header && report.header.glibcVersionRuntime)
  } catch {
    return false
  }
}

function getTargetInfo() {
  const platform = process.platform
  const arch = process.arch
  const musl = isMusl()
  const libc = platform === 'linux' ? (musl ? 'musl' : 'glibc') : 'native'
  const target = `${platform}-${arch}${musl ? '-musl' : ''}`
  return { platform, arch, musl, libc, target }
}

function loadBinding() {
  const rootDir = path.join(__dirname, '..')
  const localBuildPath = path.join(rootDir, 'build', 'Release', 'faad2.node')

  try {
    return require(localBuildPath)
  } catch (err) {
    if (!err || err.code !== 'MODULE_NOT_FOUND') {
      throw err
    }
  }

  const { platform, arch, libc, target } = getTargetInfo()
  const prebuildPath = path.join(rootDir, 'prebuilds', target, 'faad2.node')

  try {
    return require(prebuildPath)
  } catch (err) {
    if (!err || err.code !== 'MODULE_NOT_FOUND') {
      throw err
    }
    throw new Error(
      `No compatible @ecliptia/faad2-native binary found for platform=${platform}, arch=${arch}, libc=${libc}. ` +
        `Tried ${localBuildPath} and ${prebuildPath}.`
    )
  }
}

if (require.main === module) {
  try {
    loadBinding()
    process.exit(0)
  } catch (err) {
    console.error(err.message)
    process.exit(1)
  }
}

module.exports = loadBinding
module.exports.loadBinding = loadBinding
module.exports.isMusl = isMusl
module.exports.getTargetInfo = getTargetInfo
