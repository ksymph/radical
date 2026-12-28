import { attachCoordinatorWorker } from './py_runtime.js';
import { ZipStreamWriter, validateEntryName } from './zip_stream.js';

export async function inWorker(script, events, run) {
  const worker = new Worker(new URL(script, import.meta.url), { type: 'module' });
  const client = attachCoordinatorWorker(worker, events);
  try {
    events?.onStart?.(client);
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
  validatePackage(entries);
  return streamPackage(target, entries, { onEntry, onChunk, onFinish });
}

function validatePackage(entries) {
  const names = new Set();
  for (const [name] of entries) {
    validateEntryName(name);
    if (names.has(name.toLowerCase())) throw new Error('Duplicate VPK entry path: ' + name);
    names.add(name.toLowerCase());
  }
  for (const name of ['eboot.bin', 'sce_sys/param.sfo', 'radical-game.txt']) {
    if (!names.has(name)) throw new Error('Missing VPK entry ' + name);
  }
}

async function streamPackage(target, entries, { onEntry, onChunk, onFinish }) {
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

// Ports with converted data keep a verified base in memory for save retries.
// Preserve the order of their generated files and stream original files from disk.
export async function writeGamePackage(target, {
  base, readBase, parseCg, ebootBytes, outputs, gameFiles, onStep = () => {},
}) {
  const entries = [...base.vpkEntries, ...outputs, ...gameFiles];
  if (ebootBytes !== undefined) {
    entries.unshift(['eboot.bin', ebootBytes]);
  }
  const baseStart = ebootBytes === undefined ? 0 : 1;
  validatePackage(entries);
  const [, executable] = entries.find(([name]) => name.toLowerCase() === 'eboot.bin');
  if (!(executable?.byteLength ?? executable?.size)) throw new Error('Missing compiled eboot.bin bytes.');

  const index = 'cg/cg-programs.txt';
  const manifest = await readBase(index);
  if (!manifest) throw new Error('Missing ' + index);
  const declared = parseCg(new TextDecoder().decode(manifest));
  const shaders = new Set(base.vpkEntries.map(([, path]) => path)
    .filter(path => path.startsWith('cg/') && path.endsWith('.cg')));
  for (const path of shaders) {
    if (!declared.has(path)) throw new Error('Base contains undeclared shader file ' + path);
  }
  for (const path of declared) {
    if (path !== index && !shaders.has(path)) throw new Error('Missing declared shader ' + path);
  }
  for (const [i, [name, path]] of base.vpkEntries.entries()) {
    const source = path === index ? manifest : await readBase(path);
    const bytes = source instanceof ArrayBuffer ? new Uint8Array(source) : source;
    if (!bytes) throw new Error('Missing verified base file ' + path);
    if (shaders.has(path) && (!bytes.byteLength || bytes.byteLength > (256 << 10)
      || bytes.includes(0) || !new TextDecoder().decode(bytes).trim())) {
      throw new Error('Invalid Cg shader source ' + path);
    }
    entries[baseStart + i] = [name, bytes];
  }

  const total = entries.reduce((sum, [, data]) => sum + (data.byteLength ?? data.size), 0);
  let done = 0;
  const report = text => onStep(Math.min(0.99, done / Math.max(1, total)), text);
  return streamPackage(target, entries, {
    onEntry(name, index) {
      report('Adding ' + name);
      const data = entries[index][1];
      if (!(data instanceof Blob)) done += data.byteLength;
    },
    onChunk(name, phase, n) {
      // Each chunk is read once for its CRC and once for writing.
      done += n / 2;
      report('Streaming ' + name);
    },
    onFinish() { report('Finalizing VPK'); },
  });
}
