import { loadPyodide } from 'https://cdn.jsdelivr.net/pyodide/v314.0.8/full/pyodide.mjs';
import { bufferWorkerReads, installPython } from './py_runtime.js';
import { bindWorkerApi, downloadBytes } from './worker_helpers.js';
import { encode } from './dxt.js';

bindWorkerApi({
  async prepare(files, build) {
    const py = await loadPyodide();
    await py.loadPackage(['numpy', 'pillow', 'lz4', 'brotli', 'attrs', 'fsspec']);
    py.registerJsModule('radical_dxt', { encode });
    await installPython(py, downloadBytes);
    const fs = py.FS;
    bufferWorkerReads(fs.filesystems.WORKERFS);
    fs.mkdirTree('/game');
    fs.mkdirTree('/out');
    fs.mount(fs.filesystems.WORKERFS, {
      blobs: Array.from(files, ([name, data]) => ({ name, data })),
    }, '/game');
    py.globals.set('build_name', build);
    const mapping = py.runPython("builder.prepare('/game', '/out', build_name)");
    try {
      const entries = [], transfer = [];
      for (const [name, path] of mapping.toJs()) {
        if (path.startsWith('/game/') && files.has(path.slice(6))) {
          entries.push([name, files.get(path.slice(6))]);
        } else if (path.startsWith('/out/')) {
          const bytes = fs.readFile(path);
          entries.push([name, bytes]);
          transfer.push(bytes.buffer);
        } else {
          throw new Error('Unknown package input ' + path);
        }
      }
      return { entries, transfer };
    } finally {
      mapping.destroy();
    }
  },
});
