import { loadDotnetAot } from './dotnet_aot.mjs';

export function loadMonoAotWasm(frameworkBaseUrl, {
  exportClass = 'PortAotExports',
  exportMethod = 'Run',
  sourceDir = 'compat',
  ...options
} = {}) {
  return loadDotnetAot(frameworkBaseUrl, ({
    exports, writeTree, inDir, workDir, outDir, persistentCallsPath, engineClassesPath,
  }, { managedDlls, compatSources, trimReflection = true }) => {
    writeTree(`${inDir}/managed`, managedDlls);
    writeTree(`${inDir}/${sourceDir}`, compatSources);
    const rc = exports[exportClass][exportMethod](
      `${inDir}/managed`, `${inDir}/bcl`, `${inDir}/${sourceDir}`,
      workDir, outDir, persistentCallsPath, engineClassesPath, Boolean(trimReflection),
    );
    return { rc };
  }, options);
}
