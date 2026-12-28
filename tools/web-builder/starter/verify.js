import { sha256Hex } from './py_runtime.js';

// Match one whole build. Never combine files from different supported versions.
export async function verifyInstall(game, selected, progress = () => {}) {
  const files = new Map();
  for (const file of selected) {
    const [, ...parts] = file.webkitRelativePath.split('/');
    const path = parts.join('/');
    if (!path || files.has(path)) throw new Error('Choose one game folder.');
    files.set(path, file);
  }
  const hashes = new Map();
  for (const build of game.builds) {
    const pins = { ...build.files };
    if (build.binary) pins[game.binary] = build.binary;
    if (build.metadata) pins[game.metadata] = build.metadata;
    const names = Object.keys(pins);
    if (!names.length || names.some(name => !files.has(name))) continue;
    let matched = true;
    for (const name of names) {
      if (!hashes.has(name)) {
        progress('Checking ' + name);
        hashes.set(name, await sha256Hex(await files.get(name).arrayBuffer()));
      }
      if (hashes.get(name) !== pins[name]) {
        matched = false;
        break;
      }
    }
    if (matched) return { files, build };
  }
  throw new Error('This folder does not match a supported build. Check the folder and game version.');
}
