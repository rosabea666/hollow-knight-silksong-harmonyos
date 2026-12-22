using Mono.Cecil;
using Mono.Cecil.Cil;

namespace SilksongPatcher;

internal static class Program
{
    const string HelperType = "SafeIo";
    const string HelperMethod = "Replace";
    const string GateType = "SilksongAspectGate";
    const string FloorField = "Floor";
    const string FloorMethod = "GetFloor";
    const string CeilingField = "Ceiling";
    const string CeilingMethod = "GetCeiling";
    const float StockFloor = 1.6f;
    const float StockCeiling = 2.3916667f;

    static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.Error.WriteLine("Usage: SilksongPatcher <redirect-file-replace|weave-builtin> ...");
            return 2;
        }
        try
        {
            return args[0] switch
            {
                "redirect-file-replace" when args.Length >= 3 => RedirectFileReplace(args[1], args[2]),
                "weave-builtin" when args.Length >= 2 => WeaveBuiltin(args[1]),
                _ => Usage(),
            };
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[SilksongPatcher] FAIL: {ex}");
            return 1;
        }
    }

    static int Usage()
    {
        Console.Error.WriteLine("Invalid command/arguments.");
        return 2;
    }

    static int RedirectFileReplace(string assemblyPath, string helperPath)
    {
        assemblyPath = Path.GetFullPath(assemblyPath);
        helperPath = Path.GetFullPath(helperPath);
        if (!File.Exists(assemblyPath)) throw new FileNotFoundException($"Missing {assemblyPath}");
        if (!File.Exists(helperPath)) throw new FileNotFoundException($"Missing {helperPath}");

        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(Path.GetDirectoryName(assemblyPath)!);
        resolver.AddSearchDirectory(Path.GetDirectoryName(helperPath)!);

        using var helper = AssemblyDefinition.ReadAssembly(helperPath);
        var safeIo = helper.MainModule.GetType(HelperType)
            ?? throw new InvalidOperationException($"{helperPath} has no type {HelperType}");
        var replacements = safeIo.Methods
            .Where(m => m.Name == HelperMethod && m.IsStatic)
            .ToDictionary(m => m.Parameters.Count);
        if (replacements.Count == 0)
            throw new InvalidOperationException($"{HelperType} has no static {HelperMethod} overloads");

        string staging = assemblyPath + ".rewritten";
        int rewritten = 0;
        int alreadyRedirected = 0;

        using (var target = AssemblyDefinition.ReadAssembly(assemblyPath, new ReaderParameters { AssemblyResolver = resolver }))
        {
            var module = target.MainModule;
            var imported = replacements.ToDictionary(kv => kv.Key, kv => module.ImportReference(kv.Value));

            foreach (var type in AllTypes(module.Types))
            {
                foreach (var method in type.Methods)
                {
                    if (!method.HasBody) continue;
                    foreach (var ins in method.Body.Instructions)
                    {
                        if (ins.OpCode != OpCodes.Call || ins.Operand is not MethodReference call) continue;
                        if (call.Name != HelperMethod) continue;
                        if (call.DeclaringType?.FullName == HelperType)
                        {
                            alreadyRedirected++;
                            continue;
                        }
                        if (call.DeclaringType?.FullName != "System.IO.File") continue;
                        if (!imported.TryGetValue(call.Parameters.Count, out var rep))
                            throw new InvalidOperationException($"No SafeIo.Replace overload for {call.Parameters.Count} args");
                        ins.Operand = rep;
                        rewritten++;
                        Console.WriteLine($"  [redirect] {type.FullName}.{method.Name}: File.Replace/{call.Parameters.Count} -> SafeIo.Replace");
                    }
                }
            }

            if (rewritten == 0 && alreadyRedirected == 0)
                throw new InvalidOperationException("No System.IO.File.Replace call sites found in Assembly-CSharp.dll");

            if (rewritten > 0)
                target.Write(staging);
        }

        if (rewritten > 0)
        {
            File.Move(staging, assemblyPath, overwrite: true);
            Console.WriteLine($"[SilksongPatcher] Redirected {rewritten} File.Replace call site(s).");
        }
        else
        {
            Console.WriteLine($"[SilksongPatcher] Already redirected ({alreadyRedirected} SafeIo.Replace call site(s)).");
        }
        return 0;
    }

    static int WeaveBuiltin(string stagedAsmDir)
    {
        stagedAsmDir = Path.GetFullPath(stagedAsmDir);
        string path = Path.Combine(stagedAsmDir, "Assembly-CSharp.dll");
        if (!File.Exists(path)) throw new FileNotFoundException($"Missing {path}");

        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(stagedAsmDir);

        var assembly = AssemblyDefinition.ReadAssembly(path, new ReaderParameters
        {
            InMemory = true,
            AssemblyResolver = resolver,
        });

        var module = assembly.MainModule;
        var type = module.GetType("ForceCameraAspect")
            ?? throw new InvalidOperationException("ForceCameraAspect type missing in Assembly-CSharp.dll");
        var method = type.Methods.FirstOrDefault(m => m.Name == "AutoScaleViewportShared" && m.HasBody)
            ?? throw new InvalidOperationException("ForceCameraAspect.AutoScaleViewportShared missing");

        var il = method.Body.Instructions;
        Instruction? floor = null;
        for (int i = 0; i + 1 < il.Count; i++)
        {
            if (!IsLoad(il[i], StockFloor) || !IsLoad(il[i + 1], StockCeiling)) continue;
            if (floor != null)
                throw new InvalidOperationException("ForceCameraAspect.AutoScaleViewportShared has multiple 1.6/2.3916667 pairs");
            floor = il[i];
        }

        if (floor == null)
        {
            if (module.GetType(GateType) != null)
            {
                Console.WriteLine("[SilksongPatcher] SilksongAspectGate already woven.");
                return WeaveCinematicsSeekGuard(stagedAsmDir);
            }
            throw new InvalidOperationException("ForceCameraAspect.AutoScaleViewportShared missing expected 1.6/2.3916667 constants");
        }

        var ceiling = floor.Next;
        var gate = module.GetType(GateType) ?? InjectGate(module);
        var floorGetter = gate.Methods.First(m => m.Name == FloorMethod);
        var ceilingGetter = gate.Methods.First(m => m.Name == CeilingMethod);

        var proc = method.Body.GetILProcessor();
        proc.Replace(floor, proc.Create(OpCodes.Call, floorGetter));
        proc.Replace(ceiling, proc.Create(OpCodes.Call, ceilingGetter));

        assembly.Write(path);
        Console.WriteLine("[SilksongPatcher] Woven SilksongAspectGate into ForceCameraAspect.AutoScaleViewportShared.");
        return WeaveCinematicsSeekGuard(stagedAsmDir);
    }

    static int WeaveCinematicsSeekGuard(string stagedAsmDir)
    {
        string path = Path.Combine(stagedAsmDir, "TeamCherry.Cinematics.dll");
        if (!File.Exists(path))
            throw new FileNotFoundException($"Missing {path}");

        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(stagedAsmDir);

        var assembly = AssemblyDefinition.ReadAssembly(path, new ReaderParameters
        {
            InMemory = true,
            AssemblyResolver = resolver,
        });

        var module = assembly.MainModule;
        var type = module.GetType("TeamCherry.Cinematics.EmbeddedCinematicVideoPlayer")
            ?? throw new InvalidOperationException("EmbeddedCinematicVideoPlayer missing in TeamCherry.Cinematics.dll");
        var setTime = type.Methods.FirstOrDefault(m => m.Name == "set_CurrentTime" && m.HasBody)
            ?? throw new InvalidOperationException("EmbeddedCinematicVideoPlayer.set_CurrentTime missing");
        var seekMethod = type.Methods.FirstOrDefault(m => m.Name == "Seek" && m.HasBody)
            ?? throw new InvalidOperationException("EmbeddedCinematicVideoPlayer.Seek missing");
        var isPlayingGetterMethod = type.Methods.FirstOrDefault(m => m.Name == "get_IsPlaying" && m.HasBody)
            ?? throw new InvalidOperationException("EmbeddedCinematicVideoPlayer.get_IsPlaying missing");

        var requestedTimeField = type.Fields.First(f => f.Name == "requestedTime");
        var isPreparedField = type.Fields.First(f => f.Name == "isPrepared");
        var videoPlayerField = type.Fields.First(f => f.Name == "videoPlayer");
        var lastSeekedTimeField = type.Fields.First(f => f.Name == "lastSeekedTime");

        // Idempotency check: already starts with `this.requestedTime = value;`
        var existing = setTime.Body.Instructions;
        if (existing.Count >= 3 &&
            existing[0].OpCode == OpCodes.Ldarg_0 &&
            existing[1].OpCode == OpCodes.Ldarg_1 &&
            existing[2].OpCode == OpCodes.Stfld &&
            existing[2].Operand is FieldReference fr &&
            fr.Name == "requestedTime")
        {
            Console.WriteLine("[SilksongPatcher] EmbeddedCinematicVideoPlayer.set_CurrentTime seek guard already woven.");
            return 0;
        }

        static MethodReference FindCall(MethodDefinition m, string typeFullName, string methodName)
            => m.Body.Instructions
                .Where(i => i.Operand is MethodReference)
                .Select(i => (MethodReference)i.Operand)
                .FirstOrDefault(mr => mr.DeclaringType.FullName == typeFullName && mr.Name == methodName)
                ?? throw new InvalidOperationException($"Reference {typeFullName}::{methodName} not found in {m.FullName}");

        var vpSetTime = FindCall(seekMethod, "UnityEngine.Video.VideoPlayer", "set_time");
        var vpCanSetTime = FindCall(seekMethod, "UnityEngine.Video.VideoPlayer", "get_canSetTime");
        var vpIsPlaying = FindCall(isPlayingGetterMethod, "UnityEngine.Video.VideoPlayer", "get_isPlaying");
        var objOpInequality = FindCall(seekMethod, "UnityEngine.Object", "op_Inequality");
        var mathfApprox = FindCall(seekMethod, "UnityEngine.Mathf", "Approximately");

        setTime.Body.Instructions.Clear();
        setTime.Body.Variables.Clear();
        setTime.Body.ExceptionHandlers.Clear();
        setTime.Body.InitLocals = false;

        var il = setTime.Body.GetILProcessor();
        var ret = il.Create(OpCodes.Ret);
        var doSeek = il.Create(OpCodes.Ldarg_0);

        // this.requestedTime = value;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldarg_1));
        il.Append(il.Create(OpCodes.Stfld, requestedTimeField));

        // if (!this.isPrepared) return;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldfld, isPreparedField));
        il.Append(il.Create(OpCodes.Brfalse, ret));

        // if (!(this.videoPlayer != null)) return;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldfld, videoPlayerField));
        il.Append(il.Create(OpCodes.Ldnull));
        il.Append(il.Create(OpCodes.Call, objOpInequality));
        il.Append(il.Create(OpCodes.Brfalse, ret));

        // if (!this.videoPlayer.canSetTime) return;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldfld, videoPlayerField));
        il.Append(il.Create(OpCodes.Callvirt, vpCanSetTime));
        il.Append(il.Create(OpCodes.Brfalse, ret));

        // if (!Mathf.Approximately(this.lastSeekedTime, value)) goto doSeek;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldfld, lastSeekedTimeField));
        il.Append(il.Create(OpCodes.Ldarg_1));
        il.Append(il.Create(OpCodes.Call, mathfApprox));
        il.Append(il.Create(OpCodes.Brfalse, doSeek));

        // if (!this.videoPlayer.isPlaying) return;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldfld, videoPlayerField));
        il.Append(il.Create(OpCodes.Callvirt, vpIsPlaying));
        il.Append(il.Create(OpCodes.Brfalse, ret));

        // doSeek:
        // this.lastSeekedTime = value;
        il.Append(doSeek);
        il.Append(il.Create(OpCodes.Ldarg_1));
        il.Append(il.Create(OpCodes.Stfld, lastSeekedTimeField));

        // this.videoPlayer.time = (double)value;
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Ldfld, videoPlayerField));
        il.Append(il.Create(OpCodes.Ldarg_1));
        il.Append(il.Create(OpCodes.Conv_R8));
        il.Append(il.Create(OpCodes.Callvirt, vpSetTime));

        il.Append(ret);

        assembly.Write(path);
        Console.WriteLine("[SilksongPatcher] Woven pre-play seek guard into EmbeddedCinematicVideoPlayer.set_CurrentTime.");
        return 0;
    }

    static bool IsLoad(Instruction ins, float value)
        => ins.OpCode == OpCodes.Ldc_R4 && ins.Operand is float f && f.Equals(value);

    static TypeDefinition InjectGate(ModuleDefinition module)
    {
        var type = new TypeDefinition(
            "",
            GateType,
            TypeAttributes.Public | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.Class | TypeAttributes.BeforeFieldInit,
            module.TypeSystem.Object);

        AddGate(module, type, FloorField, FloorMethod, StockFloor);
        AddGate(module, type, CeilingField, CeilingMethod, StockCeiling);
        module.Types.Add(type);
        return type;
    }

    static void AddGate(ModuleDefinition module, TypeDefinition type, string fieldName, string methodName, float stock)
    {
        var single = module.TypeSystem.Single;
        var field = new FieldDefinition(fieldName, FieldAttributes.Public | FieldAttributes.Static, single);
        type.Fields.Add(field);

        var getter = new MethodDefinition(
            methodName,
            MethodAttributes.Public | MethodAttributes.Static | MethodAttributes.HideBySig,
            single);

        var il = getter.Body.GetILProcessor();
        var fallback = il.Create(OpCodes.Ldc_R4, stock);

        il.Append(il.Create(OpCodes.Ldsfld, field));
        il.Append(il.Create(OpCodes.Ldc_R4, 1f));
        il.Append(il.Create(OpCodes.Blt_Un_S, fallback));
        il.Append(il.Create(OpCodes.Ldsfld, field));
        il.Append(il.Create(OpCodes.Ret));
        il.Append(fallback);
        il.Append(il.Create(OpCodes.Ret));

        type.Methods.Add(getter);
    }

    static IEnumerable<TypeDefinition> AllTypes(IEnumerable<TypeDefinition> types)
    {
        foreach (var t in types)
        {
            yield return t;
            foreach (var n in AllTypes(t.NestedTypes)) yield return n;
        }
    }
}
