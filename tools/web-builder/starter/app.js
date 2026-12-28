import { verifyInstall } from './verify.js';

const byId = id => document.getElementById(id);
const folder = byId('folder'), drop = byId('drop'), save = byId('save');
const status = (message, error = false) => {
  byId('status').textContent = message;
  byId('status').classList.toggle('err', error);
};

async function start() {
  const response = await fetch('config.json', { cache: 'no-cache' });
  if (!response.ok) throw new Error('Failed to load the builder configuration.');
  const { title, instructions, game, packageName } = await response.json();
  byId('title').textContent = document.title = title;
  byId('mode').textContent = packageName ? 'VPK builder' : 'Install check only';
  byId('help').textContent = instructions;
  for (const build of game.builds) {
    const li = document.createElement('li');
    li.textContent = build.name;
    byId('builds').append(li);
  }
  if (!globalThis.crypto?.subtle) throw new Error('Open this page over HTTPS or localhost.');
  status('Choose your installed game to verify its version.');
  drop.disabled = false;
  drop.onclick = () => folder.click();
  let install;
  folder.onchange = async () => {
    if (!folder.files.length) return;
    drop.disabled = true;
    save.hidden = true;
    install = null;
    try {
      install = await verifyInstall(game, folder.files, status);
      status('Verified ' + install.build.name + '.');
      save.hidden = !packageName;
    } catch (error) {
      status(error.message, true);
    } finally {
      folder.value = '';
      drop.disabled = false;
    }
  };
  save.onclick = async () => {
    drop.disabled = save.disabled = true;
    try {
      if (!window.showSaveFilePicker) throw new Error('Saving a VPK requires a desktop Chromium browser.');
      const target = await window.showSaveFilePicker({ suggestedName: packageName });
      const { buildVpk } = await import('./package.js');
      await buildVpk(target, game, install, status);
      status('Saved ' + target.name + '.');
    } catch (error) {
      status(error.name === 'AbortError' ? 'Save cancelled.' : error.message, error.name !== 'AbortError');
    } finally {
      drop.disabled = save.disabled = false;
    }
  };
}

start().catch(error => status(error.message, true));
