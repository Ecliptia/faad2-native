const binding = require('./binding.cjs')

const FORMAT_MAP = {
  float32: 0,
  int16: 1,
  planar: 2
}

const OUT_FLOAT32 = 0
const OUT_INT16 = 1
const OUT_PLANAR = 2

function configureThreadPool(options = {}) {
  const threads = typeof options === 'number' ? options : options?.threads ?? 0
  return binding.configureThreadPool(Number(threads) || 0)
}

class FAAD2NodeDecoder {
  static configureThreadPool(options = {}) {
    return configureThreadPool(options)
  }

  constructor(options = {}) {
    const maxQueueSize =
      typeof options?.maxQueueSize === 'number' && options.maxQueueSize > 0
        ? Math.floor(options.maxQueueSize)
        : 256
    this._native = new binding.NativeDecoder(maxQueueSize)
    this.ready = Promise.resolve()
  }

  get initialized() {
    return this._native.initialized
  }

  get sampleRate() {
    return this._native.sampleRate
  }

  get channels() {
    return this._native.channels
  }

  get lastErrorCode() {
    return this._native.lastErrorCode
  }

  get lastErrorMessage() {
    return this._native.lastErrorMessage
  }

  get lastNullReason() {
    return this._native.lastNullReason
  }

  async configure(ascOrFirstFrame, autoDetect = true) {
    await this.ready
    this._native.configure(ascOrFirstFrame, Boolean(autoDetect))
  }

  decode(frameData) {
    return this._native.decodeSync(frameData, OUT_FLOAT32)
  }

  decodeInt16(frameData) {
    return this._native.decodeSync(frameData, OUT_INT16)
  }

  decodePlanar(frameData) {
    return this._native.decodeSync(frameData, OUT_PLANAR)
  }

  decodeAsync(frameOrFrames, options = {}) {
    const fmtName = typeof options === 'string' ? options : options?.format ?? 'float32'
    const fmt = FORMAT_MAP[fmtName] ?? OUT_FLOAT32
    const includeStatus = typeof options === 'object' && options !== null ? Boolean(options.includeStatus) : false
    return this._native.decodeAsync(frameOrFrames, fmt, includeStatus)
  }

  decodeInt16Async(frameOrFrames) {
    return this._native.decodeAsync(frameOrFrames, OUT_INT16)
  }

  decodePlanarAsync(frameOrFrames) {
    return this._native.decodeAsync(frameOrFrames, OUT_PLANAR)
  }

  reset() {
    this._native.reset()
  }

  free() {
    this.reset()
  }

  destroy() {
    this._native.destroy()
  }
}

function getCapabilities() {
  return binding.getCapabilities()
}

function getVersion() {
  return binding.getVersion()
}

module.exports = FAAD2NodeDecoder
module.exports.default = FAAD2NodeDecoder
module.exports.FAAD2NodeDecoder = FAAD2NodeDecoder
module.exports.configureThreadPool = configureThreadPool
module.exports.getCapabilities = getCapabilities
module.exports.getVersion = getVersion
