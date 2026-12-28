import { attachCoordinatorWorker } from './py_runtime.js';
import { ZipStreamWriter, validateEntryName } from './zip_stream.js';

export async function inWorker(script, events, run) {
  const worker = new Worker(new URL(script, import.meta.url), { type: 'module' });
  const client = attachCoordinatorWorker(worker, events);
  try {
    return await run(client);
  } finally {
    client.terminate();
  }
}

// The caller has already terminated the translator to free its WASM heap.
export function compileSources(script, events, sources) {
  const { generatedH, cppFiles, headersGz, sdkGz, llvmGz, vecWasm } = sources;
  const transfer = [generatedH, ...cppFiles.values(), headersGz, sdkGz, llvmGz, vecWasm].map(b => b.buffer);
  return inWorker(script, events, client => client.call('buildEboot', [sources], transfer));
}

// Entries hold bytes, disk-backed Blobs or lazy readers for pinned base files.
// Validate every destination before opening the user's file.
export async function writePackage(target, entries, { onEntry, onChunk, onFinish } = {}) {
  const names = new Set();
  for (const [name] of entries) {
    validateEntryName(name);
    if (names.has(name.toLowerCase())) throw new Error('Duplicate VPK entry ' + name);
    names.add(name.toLowerCase());
  }
  for (const name of ['eboot.bin', 'sce_sys/param.sfo', 'radical-game.txt']) {
    if (!names.has(name)) throw new Error('Missing VPK entry ' + name);
  }
  const stream = await target.createWritable();
  try {
    const zip = new ZipStreamWriter(stream);
    for (const [name, source] of entries) {
      onEntry?.(name, zip.entries.length);
      const data = typeof source === 'function' ? await source() : source;
      if (data instanceof Blob) {
        await zip.addBlob(name, data, (phase, n) => onChunk?.(name, phase, n));
      } else {
        await zip.addBytes(name, data);
      }
    }
    onFinish?.();
    return await zip.finish();
  } catch (error) {
    await stream.abort().catch(() => {});
    throw error;
  }
}
