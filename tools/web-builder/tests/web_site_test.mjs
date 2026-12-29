import assert from 'node:assert/strict';
import { gzipSync } from 'node:zlib';
const web = process.argv[2];
const { browserCompileLimits, browserWorkerCount, unpackLlvm } = await import(web + 'browser_compile.js');
const { sha256Hex, attachCoordinatorWorker } = await import(web + 'py_runtime.js');
const { verifyInstall } = await import(web + 'verify.js');
const { buildVpk, writePackage } = await import(web + 'package.js');
const { encodeBlocks } = await import(web + 'dxt.js');

const big = { hardwareConcurrency: 24, deviceMemory: 8 };
assert.equal(browserWorkerCount(big), 8);
const mockBytes = mib => ({ byteLength: mib << 20 });
assert.deepEqual(browserCompileLimits(mockBytes(12), [mockBytes(1)], big), { workerCount: 8 });
assert.deepEqual(browserCompileLimits(mockBytes(72), [mockBytes(1)], big), { workerCount: 2, compileTimeoutMs: 900000 });
assert.deepEqual(browserCompileLimits(mockBytes(12), [mockBytes(1), mockBytes(45)], big), { workerCount: 2, compileTimeoutMs: 900000 });
assert.equal(browserCompileLimits(mockBytes(72), [], { ...big, deviceMemory: 2 }).workerCount, 1);
assert.equal(browserWorkerCount({ hardwareConcurrency: 24, deviceMemory: 0 }), 4);
assert.equal(browserWorkerCount({ hardwareConcurrency: 10, deviceMemory: 8 }), 5);
assert.equal(browserWorkerCount({ hardwareConcurrency: 16, deviceMemory: 2 }), 1);
const llvm = Uint8Array.of(1, 2, 3);
const spec = { size: 3, sha256: await sha256Hex(llvm) };
assert.deepEqual(await unpackLlvm(gzipSync(llvm), spec), llvm);
await assert.rejects(unpackLlvm(gzipSync(llvm), { ...spec, sha256: '0'.repeat(64) }), /SHA-256/);
await assert.rejects(unpackLlvm(gzipSync(llvm), null), /Missing/);
const out = new Uint8Array(8);
encodeBlocks(new Uint8Array(64).fill(255), 4, 4, 'DXT1', out);
assert.deepEqual([...out], [0, 0, 255, 255, 85, 85, 85, 85]);

const listeners = {};
const client = attachCoordinatorWorker({
  addEventListener: (key, fn) => { listeners[key] = fn; }, postMessage() {}, terminate() {},
}, { onLine: () => assert.fail('late progress') });
const pending = client.call('prepare', []);
client.terminate();
await assert.rejects(pending, /stopped/);
listeners.message({ data: { event: 'line' } });

const file = (name, bytes) => ({ webkitRelativePath: 'Chosen/' + name, arrayBuffer: async () => bytes });
const a = Uint8Array.of(1), b = Uint8Array.of(2);
const x = await sha256Hex(a), y = await sha256Hex(b);
const game = { binary: 'dll', metadata: 'meta', builds: [
  { name: 'one', binary: x, metadata: x }, { name: 'two', binary: y, metadata: y },
] };
await assert.rejects(verifyInstall(game, [file('dll', a), file('meta', b)]), /supported build/);
assert.equal((await verifyInstall(game, [file('dll', b), file('meta', b)])).build.name, 'two');
const mono = { builds: [{ name: 'mono', files: { 'M/A.dll': x } }] };
assert.equal((await verifyInstall(mono, [file('M/A.dll', a)])).build.name, 'mono');
await assert.rejects(verifyInstall(mono, [file('M/A.dll', a), file('M/A.dll', b)]), /one game/);

globalThis.self = { postMessage() {} };
await import(web + 'translate.js');
assert.equal(typeof self.onmessage, 'function');
const target = { async createWritable() {
  return { async write(data) { process.stdout.write(data); }, async close() {} };
} };
const entries = [['eboot.bin', Buffer.from('program')], ['radical-game.txt', a],
  ['sce_sys/param.sfo', b], ['Data/level0', new Blob(['level'])]];
await assert.rejects(writePackage(target, [...entries, ['EBOOT.BIN', a]]), /Duplicate/);
await assert.rejects(writePackage(target, entries.slice(1)), /Missing/);
// A failed lazy base fetch leaves the target uncommitted and can be retried.
const calls = [];
const sink = { async createWritable() {
  return {
    async write() {}, async close() { calls.push('close'); }, async abort() { calls.push('abort'); },
  };
} };
await assert.rejects(writePackage(sink, [...entries, ['base', async () => { throw Error('stale'); }]]), /stale/);
const size = await writePackage(sink, entries, {
  onEntry: name => calls.push(name),
  onChunk: (name, phase, n) => calls.push([name, phase, n]),
  onFinish: () => calls.push('finish'),
});
assert.ok(size > 0);
assert.deepEqual(calls, ['abort', ...entries.map(([name]) => name),
  ['Data/level0', 'hash', 5], ['Data/level0', 'write', 5], 'finish', 'close']);

// Only the network and the WASM workers are substituted. Exercise the
// actual request order, worker disposal, pinned DLL selection and ZIP output.
let live = false;
const requests = [];
globalThis.Worker = class {
  constructor() {
    assert.equal(live, false);
    live = true;
    this.events = {};
  }
  addEventListener(type, callback) { this.events[type] = callback; }
  terminate() { live = false; }
  postMessage({ fn, args, id }, transfer) {
    requests.push(fn);
    const byte = () => Uint8Array.of(1);
    let result;
    if (fn === 'prepare') {
      result = { entries: entries.slice(3) };
    } else if (fn === 'buildManaged') {
      assert.deepEqual(args[0].managedDlls.map(([name]) => name), ['A.dll']);
      assert.equal(transfer.length, 1);
      result = { generatedH: byte(), cppFiles: new Map([['a.cpp', byte()]]),
        headersGz: byte(), sdkGz: byte(), llvmGz: byte(), vecWasm: byte() };
    } else if (fn === 'buildEboot') {
      assert.equal(transfer.length, 6);
      result = { ebootBytes: Buffer.from('program') };
    }
    this.events.message({ data: { id, result } });
  }
};
globalThis.fetch = async path => {
  if (path === 'base/base-manifest.json') return Response.json({
    files: ['radical-game.txt', 'sce_sys/param.sfo'].map(name =>
      ({ path: 'vpk/' + name, size: 1, sha256: x })),
  });
  return new Response(a);
};
const install = await verifyInstall(mono, [file('M/A.dll', a), file('M/Unused.dll', b)]);
await buildVpk(target, { managed_dir: 'M' }, install, () => {});
assert.equal(live, false);
assert.deepEqual(requests, ['prepare', 'prepareManaged', 'buildManaged', 'buildEboot']);
const { inWorker, writeGamePackage } = await import(web + 'browser_build.js');
await assert.rejects(inWorker('translate.js', {}, async () => { throw Error('bad input'); }), /bad input/);
assert.equal(live, false);

let current;
const cancelled = inWorker('translate.js', { onStart: client => { current = client; } },
  async client => { await Promise.resolve(); return client.call('stale', []); });
current.terminate();
await assert.rejects(cancelled, /stopped/);
assert.equal(live, false);

const baseNames = ['radical-game.txt', 'sce_sys/param.sfo', 'cg/cg-programs.txt', 'cg/pass.cg'];
const progress = [];
const specGame = {
  base: { vpkEntries: baseNames.map(name => [name, name]) },
  readBase: async () => Uint8Array.of(70),
  parseCg: () => new Set(['cg/pass.cg']),
  ebootBytes: a,
  outputs: [['data/scenes', a]],
  gameFiles: [['data/stream', new Blob(['audio'])]],
  onStep: fraction => progress.push(fraction),
};
await writeGamePackage(sink, specGame);
assert.deepEqual(progress, [...progress].sort((a, b) => a - b));
const unopened = { createWritable: () => assert.fail('invalid package opened the destination') };
await assert.rejects(writeGamePackage(unopened, { ...specGame, parseCg: () => new Set() }), /undeclared/);
await assert.rejects(writeGamePackage(unopened, { ...specGame, readBase: () => Uint8Array.of(0) }), /Invalid Cg/);
await assert.rejects(writeGamePackage(unopened, { ...specGame, gameFiles: [['DATA/SCENES', a]] }), /Duplicate/);
await writeGamePackage(sink, { ...specGame, readBase: () => Uint8Array.of(70).buffer });
await assert.rejects(writeGamePackage(unopened, {
  ...specGame, ebootBytes: undefined, outputs: [['eboot.bin', new Uint8Array()]],
}), /Missing compiled/);
