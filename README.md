# @ecliptia/faad2-native

Addon nativo N-API em C do decoder AAC **FAAD2 2.11.4** para Node.js — substituto drop-in do `@ecliptia/faad2-wasm`, com decodificação **síncrona** e **assíncrona em threads nativas** (`decodeAsync`), sem travar o event loop e sem depender do threadpool da libuv.

> **Base oficial travada:** [`knik0/faad2`](https://github.com/knik0/faad2) tag `2.11.4` (`e8e76f0a44db45aed773a3f62fe35a63c867a738`).

## Por que migrar do WASM?

| | `@ecliptia/faad2-wasm` (2.11.2) | `@ecliptia/faad2-native` (2.11.4) |
|---|---|---|
| Thread de execução | Event loop (JS) | Síncrono ou pool nativo próprio (`decodeAsync`) |
| Taxas suportadas | 9 taxas (11.025/12/24 kHz viravam `0`) | Todas as taxas informadas pelo FAAD2 |
| AAC-LC mono | Estouro da pilha de 64 KB do WASM no caminho de PS | Corrigido (stack nativa / 2 MB nas workers) e `ch=1` no FAAD2 2.11.4 |
| Dependências de runtime | `mp4box` | Nenhuma (zero deps) |
| HE-AAC v1 44.1 kHz (600 frames) | `248.3 µs/frame` (`4.027 f/s`) | `182.8 µs/frame` sync / **`81.1 µs/frame` (`12.330 f/s`)** em 4 decoders async |

## Instalação

```bash
npm install @ecliptia/faad2-native
```

O pacote carrega binários pré-compilados via [lib/load.cjs](lib/load.cjs) em `prebuilds/<platform>-<arch>[-musl]/faad2.node` (8 targets: `linux-x64`, `linux-x64-musl`, `linux-arm64`, `linux-arm64-musl`, `win32-x64`, `win32-arm64`, `darwin-x64`, `darwin-arm64`) e faz fallback automático para compilação local com `node-gyp rebuild` usando o código-fonte do FAAD2 2.11.4 já embutido no pacote npm.

## Uso (drop-in do `@ecliptia/faad2-wasm`)

```js
import FAAD2NodeDecoder, { configureThreadPool } from '@ecliptia/faad2-native'

// Opcional: configurar tamanho do pool global antes do primeiro decodeAsync()
// (ou defina a variável de ambiente FAAD2_NATIVE_THREADS)
configureThreadPool({ threads: 4 })

const decoder = new FAAD2NodeDecoder({ maxQueueSize: 256 })
await decoder.ready
await decoder.configure(firstAdtsFrame, true) // ou configure(asc, false)

// Síncrono (compatível com @ecliptia/faad2-wasm)
const f32 = decoder.decode(frame)        // { pcm: Float32Array, sampleRate, channels, samplesPerChannel } | null
const i16 = decoder.decodeInt16(frame)   // { pcm: Int16Array, sampleRate, channels, samplesPerChannel } | null
const pln = decoder.decodePlanar(frame)  // { channelData: Float32Array[], sampleRate, channels } | null

// Assíncrono em thread nativa (frame único ou lote FIFO)
const one = await decoder.decodeAsync(frame)
const batch = await decoder.decodeAsync(framesArray, { format: 'float32' }) // 'float32' | 'int16' | 'planar'

decoder.destroy()
```

### Notas de comportamento

- **Frame 0 (priming do FAAD2):** em `faad2/libfaad/decoder.c`, para perfis diferentes de LD, o primeiro frame (`hDecoder->frame <= 1`) retorna `null` (`samples = 0`) por delay interno de overlap-add do MDCT.
- **Significado de `null`:** sempre que `decode*()` ou `decodeAsync()` retornar `null`, consulte:
  - `decoder.lastNullReason`: `'none'` | `'priming'` | `'error'` | `'destroyed'` | `'empty'`
  - `decoder.lastErrorCode`: código retornado por `NeAACDecFrameInfo.error` (`0` se não foi erro)
  - `decoder.lastErrorMessage`: mensagem de `NeAACDecGetErrorMessage(code)` (ou `null`)
- **ADTS:** cabeçalhos ADTS (7 bytes, ou 9 com CRC) são removidos automaticamente antes do decode, seguidos por 64 bytes zerados.
- **HE-AAC e taxas ≤ 24 kHz:** por padrão o FAAD2 faz upsampling implícito SBR 2× (ex.: `11025 → 22050`, `12000 → 24000`, `24000 → 48000`). Use sempre o `sampleRate` retornado em cada frame.
- **`decodeInt16`:** faz clamp explícito em `[-1.0, 1.0]` (`NaN → 0`) **antes** da conversão em `double` e do cast `(int16_t)(sd * 32767.0)`, evitando UB e garantindo paridade bit-exata (`maxDiff = 0`).
- **Sync durante async:** chamar `decode*()`, `configure()` ou `reset()` no mesmo decoder enquanto há `decodeAsync()` em andamento lança erro explícito.
- **`destroy()` durante jobs:** nunca bloqueia e **nunca rejeita** Promises pendentes — resolve com `null` (ou array de `null`s em lote) para evitar `unhandledRejection`. A memória só é liberada após o término do job em voo.
- **Backpressure:** cada decoder limita a fila assíncrona em `maxQueueSize` (default `256`). Ao exceder, `decodeAsync()` lança erro imediatamente.
- **`worker_threads`:** a fila de concluídos e a TSFN são por ambiente N-API (`napi_set_instance_data`). O pool de threads é compartilhado no processo; encerrar um worker não encerra o pool.
- **Event loop:** jobs pendentes seguram o processo vivo; decoders ociosos não.
- **GC:** sem `destroy()`, o finalizer N-API libera o handle e buffers nativos quando o objeto é coletado.

## Scripts de desenvolvimento

```bash
npm run build         # gera faad.h e compila via node-gyp
npm run build:asan    # build com AddressSanitizer (Linux/macOS)
npm run build:tsan    # build com ThreadSanitizer (Linux/macOS)
npm run test:sync     # paridade vs WASM, taxas especiais e segurança/isolamento
npm run test:async    # decodeAsync, FIFO, backpressure, destroy, worker_threads
npm run test:worker-stress  # 100x worker.terminate() com jobs em voo
npm run test:memory         # estabilidade de RSS com e sem destroy()
npm run test:stress   # carga concorrente para ASan/TSan
npm run bench         # benchmark WASM vs native sync vs native async
```

## Status de validação

- **Validado no CI (`.github/workflows/prebuild.yml`):** **ASan** (incluindo `100× worker.terminate`), **TSan** (harness C puro + testes do addon Node via `setarch -R`), fixtures reais `fdkaac` de **HE-AAC v1/v2**, geração dos **8 prebuilds** (`linux-x64`, `linux-x64-musl`, `linux-arm64`, `linux-arm64-musl`, `win32-x64`, `win32-arm64`, `darwin-x64`, `darwin-arm64`), `pack` e **instalação limpa sem compilador** (Node 20/22/24 em Debian/Alpine, Windows x64/arm64 e macOS x64).
- **Validado localmente (Windows x64, Node v26.13.0, MSVC VS 2026 BuildTools):** paridade bit-exata (`0.0`) em AAC-LC 44.1/48 kHz estéreo, HE-AAC v1 44.1/48 kHz estéreo, ADTS 9B com CRC, `decodeInt16` (`maxDiff=0`), `decodePlanar`, isolamento mono/corrompido/truncado, taxas 11.025/12/24 kHz, `decodeAsync`, `worker_threads` (incluindo `terminate()` mid-flight) e estabilidade de memória.

## Licença

Este pacote é distribuído sob **AGPL-3.0-or-later**, mantendo os avisos de copyright de Jonas Ohrstrom, Ecliptia e M. Bakker / Nero AG.

- **FAAD2** é licenciado sob **GPL-2.0-or-later**.
- Aviso obrigatório (seção 2c da GPLv2): **Code from FAAD2 is copyright (c) Nero AG, www.nero.com**
- Veja [LICENSE](LICENSE) e `faad2/COPYING` para os termos completos e obrigações ao distribuir (incluir textos de licença, disponibilizar código-fonte correspondente e obrigação AGPL-3.0 para serviços de rede modificados).
