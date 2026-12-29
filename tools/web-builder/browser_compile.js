// Browser ARM compilation shared by the Radical ports. Adapted from
// xob0t/superhot-radical and xob0t/rubinite-radical (MIT, (c) 2026 xob0t).
import { gunzipBytes, unpackTarGz, verifyArtifactBytes } from './aot_tar.js';
import { buildVitaEboot, recommendWorkerCount } from './aot_compile.js';
import { createBrowserCompilePool } from './aot_pool.js';

// Uncompressed file bytes and archive bytes (including tar padding), in MiB.
const archiveLimits = {
  sources: [32, 40],
  unity: [64, 72],
  bcl: [256, 280],
  headers: [256, 256],
  sdk: [512, 512],
};

export function unpackToolArchive(kind, bytes) {
  const [files, archive] = archiveLimits[kind];
  return unpackTarGz(bytes, { maxTotalBytes: files << 20, maxArchiveBytes: archive << 20 });
}

export async function unpackLlvm(bytes, spec) {
  if (!spec) throw new Error('Missing uncompressed LLVM digest');
  const llvm = await gunzipBytes(bytes, null, { maxBytes: 128 << 20 });
  return verifyArtifactBytes(llvm, spec, 'aot/llvm.wasm');
}

export function browserWorkerCount({
  hardwareConcurrency = globalThis.navigator?.hardwareConcurrency || 4,
  deviceMemory = globalThis.navigator?.deviceMemory || 0,
} = {}) {
  // The translator has been released. Each Clang instance owns a WASM heap.
  if (deviceMemory >= 8 && hardwareConcurrency >= 8) {
    return Math.min(8, Math.floor(hardwareConcurrency / 2));
  }
  return recommendWorkerCount({ maxWorkers: 4, hardwareConcurrency, deviceMemory: deviceMemory || 8 });
}

// Each Clang worker keeps a copy of the precompiled header and its own
// WASM heap. Large metadata units can take several minutes on a busy PC.
export function browserCompileLimits(generatedH, cppFiles, hardware) {
  const workers = browserWorkerCount(hardware);
  const large = generatedH.byteLength >= (64 << 20) ||
    Array.from(cppFiles.values()).some(unit => unit.byteLength >= (32 << 20));
  return large ? { workerCount: Math.min(2, workers), compileTimeoutMs: 15 * 60000 }
               : { workerCount: workers };
}

// The PCH and all of its consumers must use identical flags and C++ headers.
export function compileInBrowser({
  workerCount = browserWorkerCount(), compileTimeoutMs, extraCcFlags = ['-fpch-instantiate-templates'], ...build
}) {
  const { llvmModule, headers, generatedH, cxxVersion } = build;
  const compilePool = createBrowserCompilePool({
    llvmModule, headers, generatedH, workerCount, compileTimeoutMs, cxxVersion, extraFlags: extraCcFlags,
  });
  return buildVitaEboot({ ...build, compilePool, extraCcFlags });
}

// Run in a fresh worker after disposing of the managed translator.
export async function compileTranslated({
  generatedH, cppFiles, headersGz, sdkGz, llvmGz, vecWasm, llvmUncomp,
}, { line = () => {}, step = () => {} } = {}) {
  const [headersMap, sdkMap, llvmBytes] = await Promise.all([
    unpackToolArchive('headers', headersGz),
    unpackToolArchive('sdk', sdkGz),
    unpackLlvm(llvmGz, llvmUncomp),
  ]);

  step(0.45, 'Compiling WebAssembly Clang/LLD modules...');
  const [llvmModule, vitaElfCreateModule] = await Promise.all([
    WebAssembly.compile(llvmBytes),
    WebAssembly.compile(vecWasm),
  ]);

  const { workerCount, compileTimeoutMs } = browserCompileLimits(generatedH, cppFiles);
  line(`Compiling for ARMv7 with ${workerCount} workers`);
  const res = await compileInBrowser({
    llvmModule,
    vitaElfCreateModule,
    headers: headersMap,
    sdkFiles: sdkMap,
    generatedH,
    cppFiles,
    workerCount,
    compileTimeoutMs,
    fselfOptions: { safe: true },
    onProgress: ({ stage, done, total, fraction, text }) => {
      if (stage !== 'compile' || !done || done % 32 === 0 || done === total) line(text);
      step(0.48 + 0.50 * Math.max(0, Math.min(1, fraction || 0)), text || 'Compiling PS Vita executable...');
    },
  });

  const { tuCount, pchMs, compileWallMs, linkMs } = res.stats;
  const seconds = (ms) => (ms / 1000).toFixed(1);
  line(`ARM timings: header ${seconds(pchMs)} s, compilation ${seconds(compileWallMs)} s, link ${seconds(linkMs)} s`);
  const ebootBytes = res.ebootBytes instanceof Uint8Array ? res.ebootBytes : new Uint8Array(res.ebootBytes);
  const outBuf = ebootBytes.byteOffset === 0 && ebootBytes.byteLength === ebootBytes.buffer.byteLength
    ? ebootBytes.buffer
    : ebootBytes.slice().buffer;
  line(`Compiled eboot.bin: ${(outBuf.byteLength / 1048576).toFixed(2)} MiB (${tuCount} TUs, ${workerCount} workers)`);
  step(1.0, 'eboot.bin compiled');
  return {
    ebootBytes: outBuf,
    tuCount,
    transfer: [outBuf],
  };
}
