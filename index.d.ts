export type BinaryInput = Buffer | Uint8Array | ArrayBuffer

export type OutputFormat = 'float32' | 'int16' | 'planar'

export type NullReason = 'none' | 'priming' | 'error' | 'destroyed' | 'empty'

export interface DecodeFloat32Result {
  pcm: Float32Array
  sampleRate: number
  channels: number
  samplesPerChannel: number
}

export interface DecodeInt16Result {
  pcm: Int16Array
  sampleRate: number
  channels: number
  samplesPerChannel: number
}

export interface DecodePlanarResult {
  channelData: Float32Array[]
  sampleRate: number
  channels: number
}

export type DecodeResult = DecodeFloat32Result | DecodeInt16Result | DecodePlanarResult

export interface DecoderOptions {
  /** Maximum number of queued async jobs per decoder before throwing backpressure error (default: 256). */
  maxQueueSize?: number
}

export interface DecodeStatusEnvelope<T = DecodeResult> {
  result: T | null
  reason: NullReason
  errorCode: number
  errorMessage: string | null
}

export interface DecodeAsyncOptions {
  format?: OutputFormat
  includeStatus?: boolean
}

export interface ThreadPoolOptions {
  threads?: number
}

export declare function configureThreadPool(options?: ThreadPoolOptions | number): number

export declare class FAAD2NodeDecoder {
  static configureThreadPool(options?: ThreadPoolOptions | number): number

  readonly ready: Promise<void>
  readonly initialized: boolean
  readonly sampleRate: number
  readonly channels: number
  readonly lastErrorCode: number
  readonly lastErrorMessage: string | null
  readonly lastNullReason: NullReason

  constructor(options?: DecoderOptions)
  configure(ascOrFirstFrame: BinaryInput, autoDetect?: boolean): Promise<void>
  decode(frameData: BinaryInput): DecodeFloat32Result | null
  decodeInt16(frameData: BinaryInput): DecodeInt16Result | null
  decodePlanar(frameData: BinaryInput): DecodePlanarResult | null

  decodeAsync(
    frameData: BinaryInput,
    options?: { format?: 'float32' } | 'float32'
  ): Promise<DecodeFloat32Result | null>
  decodeAsync(
    frames: BinaryInput[],
    options?: { format?: 'float32' } | 'float32'
  ): Promise<Array<DecodeFloat32Result | null>>
  decodeAsync(
    frameData: BinaryInput,
    options: { format: 'int16' } | 'int16'
  ): Promise<DecodeInt16Result | null>
  decodeAsync(
    frames: BinaryInput[],
    options: { format: 'int16' } | 'int16'
  ): Promise<Array<DecodeInt16Result | null>>
  decodeAsync(
    frameData: BinaryInput,
    options: { format: 'planar' } | 'planar'
  ): Promise<DecodePlanarResult | null>
  decodeAsync(
    frames: BinaryInput[],
    options: { format: 'planar' } | 'planar'
  ): Promise<Array<DecodePlanarResult | null>>
  decodeAsync(
    frameData: BinaryInput,
    options: { format?: 'float32'; includeStatus: true }
  ): Promise<DecodeStatusEnvelope<DecodeFloat32Result>>
  decodeAsync(
    frames: BinaryInput[],
    options: { format?: 'float32'; includeStatus: true }
  ): Promise<Array<DecodeStatusEnvelope<DecodeFloat32Result>>>
  decodeAsync(
    frameOrFrames: BinaryInput | BinaryInput[],
    options?: DecodeAsyncOptions | OutputFormat
  ): Promise<
    | DecodeResult
    | null
    | Array<DecodeResult | null>
    | DecodeStatusEnvelope
    | Array<DecodeStatusEnvelope>
  >

  decodeInt16Async(frameData: BinaryInput): Promise<DecodeInt16Result | null>
  decodeInt16Async(frames: BinaryInput[]): Promise<Array<DecodeInt16Result | null>>
  decodePlanarAsync(frameData: BinaryInput): Promise<DecodePlanarResult | null>
  decodePlanarAsync(frames: BinaryInput[]): Promise<Array<DecodePlanarResult | null>>

  reset(): void
  free(): void
  destroy(): void
}

export declare function getCapabilities(): number
export declare function getVersion(): string

export default FAAD2NodeDecoder
