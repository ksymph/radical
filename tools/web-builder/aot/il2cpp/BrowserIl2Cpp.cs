// Adapted from xob0t/t2d-radical (MIT, copyright 2026 xob0t).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Mono.Cecil;
using Dn2Cpp;
using Dn2Cpp.Radical;
using Repairs;
using Rewind.Analysis;
using Rewind.Analysis.Hir;
using Rewind.Analysis.Recover;
using Rewind.Analysis.Runtime;
using Rewind.Binary;
using Rewind.Input;
using Rewind.Metadata;
using Rewind.Model;
using Rewind.Output;

internal static class BrowserIl2Cpp
{
    private static readonly Regex PrivateImplGuidRe = new(
        @"(<PrivateImplementationDetails>\{)[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}(\})",
        RegexOptions.Compiled);

    private static bool IsDn2CppBcl(string stem)
    {
        if (string.Equals(stem, "mscorlib", StringComparison.OrdinalIgnoreCase)
            || string.Equals(stem, "netstandard", StringComparison.OrdinalIgnoreCase)
            || string.Equals(stem, "System", StringComparison.OrdinalIgnoreCase)
            || string.Equals(stem, "Mono.Security", StringComparison.OrdinalIgnoreCase)
            || string.Equals(stem, "WindowsBase", StringComparison.OrdinalIgnoreCase))
            return true;
        return stem.StartsWith("System.", StringComparison.OrdinalIgnoreCase)
            || stem.StartsWith("Microsoft.", StringComparison.OrdinalIgnoreCase);
    }

    private static bool TryComputeNonBclClosure(string dir, string[] roots, out HashSet<string> seen, out List<string> missing)
    {
        seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var missingSet = new SortedSet<string>(StringComparer.OrdinalIgnoreCase);
        var pending = new Stack<string>(roots);
        while (pending.Count > 0)
        {
            string name = pending.Pop();
            if (seen.Contains(name) || missingSet.Contains(name)) continue;
            if (IsDn2CppBcl(name)) continue;
            string file = Path.Combine(dir, name + ".dll");
            if (name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || !File.Exists(file))
            {
                missingSet.Add(name);
                continue;
            }
            seen.Add(name);
            using var mod = ModuleDefinition.ReadModule(file, new ReaderParameters { ReadingMode = ReadingMode.Deferred, InMemory = true });
            foreach (var r in mod.AssemblyReferences)
            {
                if (!IsDn2CppBcl(r.Name)) pending.Push(r.Name);
            }
        }
        missing = missingSet.ToList();
        return missing.Count == 0;
    }

    private static MethodInst? SharedBody(Il2CppModel model, ProgramAnalysis program, MethodDef method)
    {
        static bool IsObject(TypeSig t) => t is PrimitiveSig { Element: Rewind.Runtime.Il2CppTypeEnum.Object };
        static bool IsFullyShared(TypeSig t) => t is TypeDefSig { Definition: { Namespace: "Unity.IL2CPP.Metadata" } d }
            && d.Name.StartsWith("__Il2CppFullyShared", StringComparison.Ordinal);
        ulong fullyShared = 0;
        foreach (MethodInst inst in program.InstsOf(method))
        {
            if (inst.Address == 0) continue;
            if (inst.ClassArguments.All(IsObject) && inst.MethodArguments.All(IsObject)) return Open(inst.Address);
            if (fullyShared == 0
                && inst.ClassArguments.Concat(inst.MethodArguments).All(a => IsObject(a) || IsFullyShared(a)))
                fullyShared = inst.Address;
        }
        return fullyShared == 0 ? null : Open(fullyShared);

        MethodInst Open(ulong address) => new MethodInst
        {
            Method = method,
            ClassArguments = method.DeclaringType.GenericParameters.Select(p => (TypeSig)model.Sigs.GenericParam(p)).ToArray(),
            MethodArguments = method.GenericParameters.Select(p => (TypeSig)model.Sigs.GenericParam(p)).ToArray(),
            Address = address,
        };
    }

    public static int Recover(string binaryPath, string metadataPath, string signaturesPath, string rewindOutDir,
                              string version, string[] assemblies, bool exclude = false,
                              Func<MethodDef, bool> replacedByPort = null)
    {
        var sw = Stopwatch.StartNew();
        byte[] binBytes = File.ReadAllBytes(binaryPath);
        byte[] metaBytes = File.ReadAllBytes(metadataPath);
        NativeImage image = NativeImage.Load(binBytes, Path.GetFileName(binaryPath));
        UnityVersion.TryParse(version, out UnityVersion unity);
        Il2CppModel model = Il2CppModel.Load(image, metaBytes, unity, null);
        Console.WriteLine($"[1/5] Rewind loaded {model.Assemblies.Length} assemblies, {model.Methods.Length} methods ({sw.Elapsed.TotalSeconds:F2}s)");

        var found = HelperDiscovery.Discover(model, new[] { signaturesPath }, Console.WriteLine);
        Console.WriteLine($"[1/5] Rewind helpers: {found.Kinds} kinds ({found.Source})");
        if (found.Kinds < 20)
        {
            Console.Error.WriteLine($"IL2CPP: Rewind recognized only {found.Kinds} helper kinds from {signaturesPath}");
            return 11;
        }
        var program = new ProgramAnalysis(model, found.Helpers, found.Context);

        var emitter = new AssemblyEmitter(model);
        emitter.Build();
        foreach (PInvokeImport import in program.PInvokeDeclarations) emitter.SetImport(import);

#if REWIND_LINKED_IMPORTS
        foreach (var (method, symbol) in program.LinkedImports) emitter.SetEntryPoint(method, symbol);
#endif
        var selected = model.Assemblies.Where(a => exclude || assemblies.Length == 0
            ? !IsDn2CppBcl(a.Name) && !assemblies.Contains(a.Name, StringComparer.OrdinalIgnoreCase)
            : assemblies.Contains(a.Name, StringComparer.OrdinalIgnoreCase)).ToHashSet();
        if (selected.Count == 0) throw new InvalidOperationException("No assemblies selected for recovery.");
        Console.WriteLine($"[1/5] Rewind target: {string.Join(", ", selected.Select(a => a.Name))}");

        var bodies = new BodyEmitter(emitter, model)
        {
            RawAllocator = program.RawAllocator,
            TypeFromHandle = program.TypeFromHandle,
        };

        var replaced = replacedByPort == null ? new HashSet<MethodDef>()
            : model.Methods.Where(replacedByPort).ToHashSet();
        var work = new List<(MethodDef Method, MethodInst? Shared)>();
        foreach (MethodDef method in model.Methods)
        {
            if (!selected.Contains(method.DeclaringType.Assembly)) continue;
            if (!AssemblyEmitter.HasIlBody(method)) continue;
            // Keep the emitter's method declaration and placeholder when a port
            // unconditionally supplies the entire body in its repair pass.
            if (replaced.Contains(method)) continue;
            if (method.DeclaringType.GenericParameters.Length != 0 || method.GenericParameters.Length != 0)
            {
                if (SharedBody(model, program, method) is { } open) work.Add((method, open));
            }
            else if (method.Address != 0)
            {
                work.Add((method, null));
            }
        }

        int clean = 0, withGaps = 0, failed = 0;
        // Bound the lifetime of Rewind's analysis caches on large games. A fork
        // shares the image and lookup tables, but owns its per-method state.
#if REWIND_LINKED_IMPORTS
        const int batch = 2000;
        for (int start = 0; start < work.Count; start += batch)
        {
            // Rewind also analyzes callees as possible inlined code. Mark
            // replacements unavailable there, including in accessor discovery.
            foreach (var cache in new[] { program.Kept, program.KeptForAccessors })
                foreach (var method in replaced)
                    cache.Methods[(method, RecoveryCache.Whole)] = new RecoveryCache.Body(null, 0, false);
            RecoverBatch(program.Fork(), start, Math.Min(batch, work.Count - start));
            foreach (var cache in new[] { program.Kept, program.KeptForAccessors })
            {
                cache.Methods.Clear();
                cache.Instances.Clear();
                cache.Constructors.Clear();
                cache.Templates.Clear();
                cache.AccessorBodies.Clear();
            }
            GC.Collect();
        }
#else
        RecoverBatch(program, 0, work.Count);
#endif

        void RecoverBatch(ProgramAnalysis analysis, int start, int count) =>
            RecoveryThreads.Run(analysis, count, 1,
            (pipeline, offset) =>
            {
                int i = start + offset;
                try
                {
                    return (Recovered: work[i].Shared is { } open ? pipeline.Recover(open) : pipeline.Recover(work[i].Method), Failure: (Exception?)null);
                }
                catch (Exception e)
                {
                    return (Recovered: (HMethod?)null, Failure: e);
                }
            },
            (offset, rec) =>
            {
                int i = start + offset;
                if (i % 500 == 0) Console.WriteLine($"Recovering method {i + 1} of {work.Count}");
                MethodDef method = work[i].Method;
                if (rec.Failure != null || rec.Recovered == null) { failed++; return; }
                try
                {
                    string? refused = bodies.Emit(method, rec.Recovered);
                    if (refused != null) failed++;
                    else if (rec.Recovered.Problems.Count == 0) clean++;
                    else withGaps++;
                }
                catch
                {
                    failed++;
                }
            });

        string asmDir = Path.Combine(rewindOutDir, "assemblies");
        emitter.Write(asmDir);
        Console.WriteLine($"[1/5] Rewind recovered {work.Count} bodies ({clean} clean, {withGaps} gaps, {failed} stubs) in {sw.Elapsed.TotalSeconds:F2}s");
        return 0;
    }

    private static int CompileReplacement(Step step, string srcDir, string bclDir, string ilDir, string outDll)
    {
        var csFiles = Directory.GetFiles(srcDir, "*.cs").OrderBy(f => f, StringComparer.Ordinal).ToList();
        if (csFiles.Count == 0)
        {
            Console.Error.WriteLine($"{step.Name}: no .cs sources in {srcDir}");
            return 31;
        }
        var parseOpts = new CSharpParseOptions(LanguageVersion.CSharp5);
        var trees = csFiles.Select(f => CSharpSyntaxTree.ParseText(File.ReadAllText(f), parseOpts, path: f)).ToList();

        var refs = new List<MetadataReference>();
        var refNames = new[]
        {
            "System.Private.CoreLib.dll", "System.Runtime.dll", "mscorlib.dll",
            "System.dll", "System.Core.dll", "netstandard.dll",
            "System.Collections.dll", "System.Linq.dll", "System.Console.dll",
            "System.Threading.dll", "System.Text.RegularExpressions.dll",
        };
        foreach (string r in refNames.Concat(step.References.Where(n => IsDn2CppBcl(Path.GetFileNameWithoutExtension(n)))).Distinct())
        {
            string p = Path.Combine(bclDir, r);
            if (File.Exists(p)) refs.Add(MetadataReference.CreateFromFile(p));
        }
        foreach (string u in step.References.Where(n => !IsDn2CppBcl(Path.GetFileNameWithoutExtension(n))))
        {
            string p = Path.Combine(ilDir, u);
            if (!File.Exists(p))
            {
                Console.Error.WriteLine($"{step.Name}: missing replacement reference {p}");
                return 32;
            }
            refs.Add(MetadataReference.CreateFromFile(p));
        }

        var opts = new CSharpCompilationOptions(
            OutputKind.DynamicallyLinkedLibrary,
            optimizationLevel: OptimizationLevel.Release,
            deterministic: true,
            concurrentBuild: false,
            allowUnsafe: step.Unsafe,
            specificDiagnosticOptions: new Dictionary<string, ReportDiagnostic>
            {
                ["CS0618"] = ReportDiagnostic.Suppress,
                ["CS0649"] = ReportDiagnostic.Suppress,
                ["CS0414"] = ReportDiagnostic.Suppress,
                ["CS0169"] = ReportDiagnostic.Suppress,
                ["CS1701"] = ReportDiagnostic.Suppress,
                ["CS1702"] = ReportDiagnostic.Suppress,
            });
        var comp = CSharpCompilation.Create(step.Name, trees, refs, opts);
        using (var fs = File.Create(outDll))
        {
            var res = comp.Emit(fs);
            if (!res.Success)
            {
                foreach (var d in res.Diagnostics.Where(d => d.Severity == DiagnosticSeverity.Error))
                    Console.Error.WriteLine($"roslyn {step.Name}: {d}");
                return 33;
            }
        }
        // Normalize <PrivateImplementationDetails>{GUID} to match tools/recovered/build.py stable_private_impl_name.
        byte[] raw = File.ReadAllBytes(outDll);
        string ascii = Encoding.Latin1.GetString(raw);
        string fixedAscii = PrivateImplGuidRe.Replace(ascii, "${1}00000000-0000-0000-0000-000000000000$2");
        if (!ReferenceEquals(ascii, fixedAscii) && ascii != fixedAscii)
            File.WriteAllBytes(outDll, Encoding.Latin1.GetBytes(fixedAscii));
        return 0;
    }

    // Args come from Pack.driver_args. A replacement uses the stub's source directory
    // and references instead of running passes on the shipped assembly.
    public sealed record Step(string Name, string[] Args, string[] References = null,
                              bool Unsafe = false, string[] BoundBy = null);

    public static int Build(Step[] steps, string recovered, string ilDir, string bclDir,
                            string sourceDir, string gate, string cppOutDir,
                            string persistentCallsPath, string engineClassesPath, bool trimReflection)
    {
        var sw = Stopwatch.StartNew();
        string[] roots = steps.Select(a => a.Name).ToArray();
        string coreLibPath = Path.Combine(bclDir, "System.Private.CoreLib.dll");
        string runtimeShimPath = Path.Combine(bclDir, "Dn2Cpp.Runtime.dll");
        var dependencies = steps.SelectMany(a => a.References ?? Array.Empty<string>())
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        // Same stable order as the native packager: prerequisites, replacements, users.
        foreach (var step in steps.OrderBy(a => a.References != null ? 1 : dependencies.Contains(a.Name + ".dll") ? 0 : 2))
        {
            string name = step.Name;
            string output = Path.Combine(ilDir, name + ".dll");
            if (step.References != null)
            {
                Console.WriteLine($"[3/5] Compiling {name}");
                int result = CompileReplacement(step, Path.Combine(sourceDir, name), bclDir, ilDir, output);
                if (result != 0) return result;
                if (step.Args.Length > 0 && RecoveredRepairs.Run(["check", output, ..step.Args]) != 0) return 45;
                continue;
            }

            Console.WriteLine($"[4/5] Repairing {name}");
            var argv = new List<string> { "apply", name, Path.Combine(recovered, name + ".dll"), output };
            if (File.Exists(gate)) argv.Add(gate);
            argv.AddRange(step.Args);
            if (RecoveredRepairs.Run(argv.ToArray()) != 0) return 41;
        }
        foreach (var step in steps)
            foreach (var user in step.BoundBy ?? Array.Empty<string>())
                if (Bind.Run(Path.Combine(ilDir, user + ".dll"), step.Name, ilDir) != 0) return 46;

        string repairedAsm = Path.Combine(ilDir, roots[0] + ".dll");
        Console.WriteLine("[5/5] Translating repaired assemblies");
        // Resolve the repaired non-BCL closure before invoking dn2cpp.
        if (!TryComputeNonBclClosure(ilDir, roots, out var closure, out var missingRefs))
        {
            Console.Error.WriteLine($"IL2CPP: missing non-BCL assembly references: {string.Join(", ", missingRefs)}");
            return 47;
        }
        var refs = new List<string>();
        foreach (string name in closure.OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
        {
            if (string.Equals(name, roots[0], StringComparison.OrdinalIgnoreCase)) continue;
            refs.Add(Path.Combine(ilDir, name + ".dll"));
        }
        refs.Add(coreLibPath);
        refs.Add(runtimeShimPath);

        Directory.CreateDirectory(cppOutDir);
        var linkXml = new List<string>();
        List<(string Assembly, string Type)>? persistentArgTypes = null;
        if (!string.IsNullOrEmpty(persistentCallsPath) && File.Exists(persistentCallsPath))
        {
            string? lx = PersistentCalls.WriteLinkXml(persistentCallsPath, refs.Prepend(repairedAsm), cppOutDir);
            if (lx != null) linkXml.Add(lx);
            persistentArgTypes = PersistentCalls.ReadArgTypes(persistentCallsPath);
        }

        string[]? engineClassList = (!string.IsNullOrEmpty(engineClassesPath) && File.Exists(engineClassesPath))
            ? File.ReadAllLines(engineClassesPath)
                .Select(l => l.Trim())
                .Where(l => l.Length > 0 && !l.StartsWith("#", StringComparison.Ordinal))
                .ToArray()
            : null;

        var options = new TranspileOptions
        {
            Input = repairedAsm,
            References = refs,
            OutDir = cppOutDir,
            SplitBytes = 1 << 20,
            AutoRef = true,
            DefaultRefDir = bclDir,
            UseILDiet = false,
            StrippingLevel = StrippingLevel.High,
            ReflectionTrimLevel = trimReflection ? ReflectionTrimLevel.Conservative : ReflectionTrimLevel.None,
            FloatSemantics = FloatSemantics.Ieee32,
            LinkXmlFiles = linkXml,
            Backend = new RadicalBackend(
                rootAllAppMethods: true,
                rootAssemblies: roots,
                preserveListPaths: Array.Empty<string>(),
                trimEngineMetadata: trimReflection,
                invokerUnitDir: cppOutDir,
                stripUiToolkit: true,
                persistentCallArgTypes: persistentArgTypes,
                dataEngineClasses: engineClassList),
        };

        int rc = TranspileDriver.Run(options);
        Console.WriteLine($"[5/5] RadicalDn2Cpp done rc={rc} ({sw.Elapsed.TotalSeconds:F2}s)");
        return rc;
    }
}
