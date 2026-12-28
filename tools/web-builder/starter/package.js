import { attachCoordinatorWorker, readBaseChecked } from './py_runtime.js';
import { downloadBytes } from './worker_helpers.js';
import { ZipStreamWriter, validateEntryName } from './zip_stream.js';

async function inWorker(script, status, run) {
  const worker = new Worker(new URL(script, import.meta.url), { type: 'module' });
  const client = attachCoordinatorWorker(worker, { onLine: status, onStep: (_, text) => status(text) });
  try {
    return await run(client);
  } finally {
    client.terminate();
  }
}

export async function writePackage(target, entries) {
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
    for (const [name, data] of entries) {
      if (data instanceof Blob) await zip.addBlob(name, data);
      else await zip.addBytes(name, data);
    }
    await zip.finish();
  } catch (error) {
    await stream.abort().catch(() => {});
    throw error;
  }
}

export async function buildVpk(target, game, { files, build }, status) {
  const base = JSON.parse(new TextDecoder().decode(await downloadBytes('base/base-manifest.json')));
  status('Preparing game data…');
  const { entries } = await inWorker('data.js', status, client => client.call('prepare', [files, build.name]));
  const sources = await inWorker('translate.js', status, async client => {
    await client.call('prepareManaged', [base]);
    const managedDlls = [];
    const prefix = game.managed_dir + '/';
    for (const path of Object.keys(build.files).sort()) {
      if (!path.startsWith(prefix) || !path.toLowerCase().endsWith('.dll')) continue;
      managedDlls.push([path.slice(prefix.length), await files.get(path).arrayBuffer()]);
    }
    if (!managedDlls.length) throw new Error('The game pack must pin the managed DLLs.');
    return client.call('buildManaged', [{ managedDlls }], managedDlls.map(([, buf]) => buf));
  });
  const { generatedH, cppFiles, headersGz, sdkGz, llvmGz, vecWasm } = sources;
  const transfer = [generatedH, ...cppFiles.values(), headersGz, sdkGz, llvmGz, vecWasm].map(b => b.buffer);
  const { ebootBytes } = await inWorker('translate.js', status, client =>
    client.call('buildEboot', [sources], transfer));
  entries.unshift(['eboot.bin', ebootBytes]);
  for (const spec of base.files) {
    if (spec.path.startsWith('vpk/')) {
      entries.push([spec.path.slice(4), await readBaseChecked(path => downloadBytes('base/' + path), spec)]);
    }
  }
  status('Writing VPK…');
  await writePackage(target, entries);
}
