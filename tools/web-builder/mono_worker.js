// From the xob0t/superhot-radical and xob0t/rubinite-radical
// browser AOT pipelines (MIT, (c) 2026 xob0t).
import { bindWorkerApi, downloadBytes } from './worker_helpers.js';
import { compileTranslated, unpackToolArchive } from './browser_compile.js';
import { verifyArtifactBytes } from './aot_tar.js';
import { loadMonoAotWasm } from './mono_aot.mjs';

async function fetchBaseVerified(filesByPath, rel) {
  const spec = filesByPath[rel];
  if (!spec) throw new Error('Missing base manifest entry for ' + rel);
  return verifyArtifactBytes(await downloadBytes('base/' + rel), spec, rel);
}

function stripPrefix(map, prefix) {
  const out = [];
  for (const [k, v] of map.entries()) {
    if (k.startsWith(prefix)) out.push([k.slice(prefix.length), v]);
  }
  return out;
}

const line = (text) => self.postMessage({ event: 'line', text });
const step = (fraction, text) => self.postMessage({ event: 'step', fraction, text });

async function loadTranslator(filesByPath, fwPrefix, frameworkJsNames, load, validateBoot) {
  let dotnetJs;
  if (validateBoot) {
    dotnetJs = await fetchBaseVerified(filesByPath, fwPrefix + 'dotnet.js');
    validateBoot(new TextDecoder().decode(dotnetJs), filesByPath);
  }
  const fwBaseUrl = new URL(`base/${fwPrefix}`, self.location.href).href;
  return load(fwBaseUrl, {
    frameworkJsNames,
    verifyResource: async (name) => name === 'dotnet.js' && dotnetJs
      ? dotnetJs : fetchBaseVerified(filesByPath, `${fwPrefix}${name}`),
    onStdout: (txt) => {
      if (txt.startsWith('[') || txt.startsWith('pass ') || txt.startsWith('replaced ')) line(`  ${txt}`);
    },
    onStderr: (txt) => {
      if (txt.includes('ERROR') || txt.includes('fatal')) line(`  [aot] ${txt}`);
    },
  });
}

// A worker instance belongs to one build. The page can dispose of .NET
// before sending the generated sources to a fresh worker for compilation.
export function bindMonoWorker({
  fwPrefix = 'aot/port/_framework/',
  sourcePrefix = 'compat/',
  load = loadMonoAotWasm,
  validateBoot,
} = {}) {
  let toolchain = null;

  bindWorkerApi({
    async prepareManaged(baseManifest) {
      if (!baseManifest || baseManifest.format !== 3 || baseManifest.aot_mode !== 'browser') {
        throw new Error('Browser AOT requires a format-3 open-source base manifest.');
      }
      const tc = baseManifest.aot_toolchain;
      const llvmUncomp = tc && tc.llvm_uncompressed;
      if (!llvmUncomp || !Number.isSafeInteger(llvmUncomp.size) || llvmUncomp.size <= 0 || typeof llvmUncomp.sha256 !== 'string') {
        throw new Error('base-manifest.json is missing valid aot_toolchain.llvm_uncompressed metadata.');
      }

      const filesByPath = Object.fromEntries((baseManifest.files || []).map((e) => [e.path, e]));
      const frameworkJsNames = Object.keys(filesByPath)
        .filter((p) => p.startsWith(fwPrefix) && p.endsWith('.js'))
        .map((p) => p.slice(fwPrefix.length))
        .sort();

      step(0.02, 'Downloading open-source AOT toolchain...');
      line('Downloading verified open-source AOT toolchain (LLVM, SDK, headers, BCL, translator)...');

      const [sourcesGz, bclGz, headersGz, sdkGz, llvmGz, vecWasm, translator] = await Promise.all([
        fetchBaseVerified(filesByPath, 'aot/sources.tar.gz'),
        fetchBaseVerified(filesByPath, 'aot/bcl-win-11.tar.gz'),
        fetchBaseVerified(filesByPath, 'aot/headers.tar.gz'),
        fetchBaseVerified(filesByPath, 'aot/sdk.tar.gz'),
        fetchBaseVerified(filesByPath, 'aot/llvm.wasm.gz'),
        fetchBaseVerified(filesByPath, 'aot/vita-elf-create.wasm'),
        loadTranslator(filesByPath, fwPrefix, frameworkJsNames, load, validateBoot),
      ]);

      step(0.10, 'Unpacking AOT toolchain archives...');
      const [sourcesMap, bclMap] = await Promise.all([
        unpackToolArchive('sources', sourcesGz),
        unpackToolArchive('bcl', bclGz),
      ]);

      const compatSources = stripPrefix(sourcesMap, sourcePrefix);
      const bclDlls = [...bclMap.entries()].map(([k, v]) => [k.replace(/^bcl-win-11\//, ''), v]);
      if (compatSources.length === 0) {
        throw new Error('aot/sources.tar.gz contains no matching sources.');
      }

      toolchain = { translator, bclDlls, compatSources, headersGz, sdkGz, llvmGz, vecWasm, llvmUncomp };
    },

    async buildManaged({
      managedDlls,
      engineClassesBytes = null,
      persistentCallsBytes = null,
    }) {
      const { translator, bclDlls, compatSources, headersGz, sdkGz, llvmGz, vecWasm, llvmUncomp } = toolchain;
      toolchain = null;

      step(0.20, 'Repairing assemblies, building replacements, and transpiling IL to C++...');
      line(`Running managed AOT pipeline on ${managedDlls.length} player DLLs...`);
      const dllEntries = managedDlls.map(([name, buf]) => [name, new Uint8Array(buf)]);
      const tManaged = performance.now();
      const { generatedH, cppFiles } = translator.runPipeline({
        managedDlls: dllEntries,
        bclDlls,
        compatSources,
        engineClassesBytes: engineClassesBytes ? new Uint8Array(engineClassesBytes) : null,
        persistentCallsBytes: persistentCallsBytes ? new Uint8Array(persistentCallsBytes) : null,
        trimReflection: true,
      });
      const managedSec = ((performance.now() - tManaged) / 1000).toFixed(1);
      line(`Managed AOT done in ${managedSec} s (generated.h ${(generatedH.byteLength / 1048576).toFixed(1)} MiB, ${cppFiles.size} C++ TUs)`);

      // Return owned buffers. The caller can now terminate the entire .NET
      // worker, reclaiming its heap before the PCH and Clang instances coexist.
      return {
        generatedH,
        cppFiles,
        headersGz,
        sdkGz,
        llvmGz,
        vecWasm,
        llvmUncomp,
        transfer: [generatedH, ...cppFiles.values(), headersGz, sdkGz, llvmGz, vecWasm].map((b) => b.buffer),
      };
    },

    buildEboot(sources) {
      return compileTranslated(sources, { line, step });
    },
  });
}
