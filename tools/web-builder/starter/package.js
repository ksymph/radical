import { readBaseChecked } from './py_runtime.js';
import { downloadBytes } from './worker_helpers.js';
import { compileSources, inWorker, writePackage } from './browser_build.js';

export { writePackage };

export async function buildVpk(target, game, { files, build }, status) {
  const events = { onLine: status, onStep: (_, text) => status(text) };
  const base = JSON.parse(new TextDecoder().decode(await downloadBytes('base/base-manifest.json')));
  status('Preparing game data…');
  const { entries } = await inWorker('data.js', events, client => client.call('prepare', [files, build.name]));
  const sources = await inWorker('translate.js', events, async client => {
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
  const { ebootBytes } = await compileSources('translate.js', events, sources);
  entries.unshift(['eboot.bin', ebootBytes]);
  for (const spec of base.files) {
    if (spec.path.startsWith('vpk/')) {
      entries.push([spec.path.slice(4), () => readBaseChecked(path => downloadBytes('base/' + path), spec)]);
    }
  }
  status('Writing VPK…');
  await writePackage(target, entries);
}
