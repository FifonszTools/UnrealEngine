// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMSamplingProfilerSettings.h"

namespace Verse
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)

// This is used as a FuncList of functions to trace (empty == trace all)
TArray<FString> TraceFuncList;
const TArray<FString>& GetTraceFuncList()
{
	return TraceFuncList;
}

TAutoConsoleVariable<bool> CVarTrace(TEXT("verse.Trace"), false, TEXT("When true, print a trace of Verse instructions executed to the log."), ECVF_Default);
TAutoConsoleVariable<FString> CVarTraceFuncList(TEXT("verse.Trace.FuncList"), TEXT(""), TEXT("A string of a comma separated list of function names to trace."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable) {
		const FString FuncList = Variable->GetString().TrimQuotes();
		FuncList.ParseIntoArray(TraceFuncList, TEXT(","));
	}),
	ECVF_Default);
TAutoConsoleVariable<bool> CVarTraceSkipModuleTopLevel(TEXT("verse.Trace.SkipModuleTopLevel"), false, TEXT("When true, skip tracing top-level module compilation."), ECVF_Default);
TAutoConsoleVariable<bool> CVarTraceSingleStep(TEXT("verse.Trace.SingleStep"), false, TEXT("When true, require input from stdin before continuing to the next bytecode."), ECVF_Default);
TAutoConsoleVariable<bool> CVarDumpBytecode(TEXT("verse.DumpBytecode"), false, TEXT("When true, dump bytecode of all functions."), ECVF_Default);
TAutoConsoleVariable<bool> CVarDumpBytecodeAsCFG(TEXT("verse.DumpBytecodeAsCFG"), false, TEXT("When true, bytecode dumps as a CFG with liveness info.\n"), ECVF_Default);
TAutoConsoleVariable<int32> CVarHeapMinimumTrigger(TEXT("verse.HeapMinimumTrigger"), 100 * 1024 * 1024, TEXT("Minimum trigger used by FHeap"), ECVF_Default);
bool GConcurrentPostMarking = false;
FAutoConsoleVariableRef CVarConcurrentPostMarking(TEXT("verse.ConcurrentPostMarking"), GConcurrentPostMarking, TEXT("When true, FrankenGC collections that aren't full purges don't wait for Verse census, destructors and sweep, which then run concurrently with the game thread."), ECVF_ReadOnly);
TAutoConsoleVariable<int32> CVarBytecodeRegisterAllocation(
	TEXT("verse.BytecodeRegisterAllocation"),
	static_cast<int32>(BytecodeRegisterAllocation::Off),
	TEXT("When 2, run register allocation over bytecode.  When 1, still set register live ranges based on liveness.  Otherwise, set live ranges to entire procedure.\n"),
	ECVF_Default);
float GUObjectProbability = 0.0f;
FAutoConsoleVariableRef CVarUObjectProbability(TEXT("verse.UObjectProbablity"), GUObjectProbability, TEXT("Probability (0.0..1.0) that we substitute VObjects with UObjects upon creation (for testing only)."), ECVF_Default);
FRandomStream RandomUObjectProbability{42}; // Constant seed so sequence is deterministic
bool GUObjectLeniency = false;
FAutoConsoleVariableRef CVarUObjectLeniency(TEXT("verse.UObjectLeniency"), GUObjectLeniency, TEXT("When true, UObject allocation is done without the effect token in the open (see SOL-8757)."), ECVF_Default);
TAutoConsoleVariable<bool> CVarEnableVerseUnions(TEXT("verse.EnableUnions"), false, TEXT("When true, the union macro is available to every Verse program compiled in this process, bypassing the epic-internal access check. VerseVM only."), ECVF_Default);
TAutoConsoleVariable<bool> CVarEnableReactiveProgramming(TEXT("verse.EnableReactiveProgramming"), false, TEXT("When true, live variables and the await, when, upon and batch macros are available to every Verse program compiled in this process. VerseVM only. Off until reactive programming ships."), ECVF_Default);
TAutoConsoleVariable<bool> CVarEnableFunctionReport(TEXT("verse.EnableFunctionReport"), true, TEXT("When false, codegen doesn't add functions to the Verse function report. Only affects code compiled afterwards."), ECVF_Default);

// Set this before any Verse code runs: a VHeapFrame must not be called from a VStackFrame.
bool GAlwaysAllocateHeapFrames = false;
static FAutoConsoleVariableRef CVarAlwaysAllocateHeapFrames(TEXT("verse.AlwaysAllocateHeapFrames"), GAlwaysAllocateHeapFrames, TEXT("When true, every Verse call allocates its frame on the GC heap instead of the Verse stack. Set it before any Verse code runs."), ECVF_Default);

TAutoConsoleVariable<int32> CVarSamplingProfilerIntervalUs(TEXT("verse.SamplingProfiler.IntervalUs"), static_cast<int32>(SamplingProfilerDefaultIntervalMicroseconds), TEXT("Mean time between Verse sampling profiler requests, in microseconds, before jitter. The sampler clamps it to 100..2000 and to verse.SamplingProfiler.MinIntervalUs."), ECVF_Default);
TAutoConsoleVariable<bool> CVarSamplingProfilerPreciseTiming(TEXT("verse.SamplingProfiler.PreciseTiming"), false, TEXT("When true, the Verse sampling profiler spins the last verse.SamplingProfiler.SpinWindowUs before each request so requests land on their deadline. Keeps a core busy while sampling."), ECVF_Default);
TAutoConsoleVariable<int32> CVarSamplingProfilerMinIntervalUs(TEXT("verse.SamplingProfiler.MinIntervalUs"), static_cast<int32>(SamplingProfilerMinIntervalMicroseconds), TEXT("Shortest interval the Verse sampling profiler uses, in microseconds, whatever is requested. Clamped to 100..2000."), ECVF_Default);
TAutoConsoleVariable<bool> CVarSamplingProfilerAllowPreciseTiming(TEXT("verse.SamplingProfiler.AllowPreciseTiming"), !PLATFORM_LINUX, TEXT("When false, the Verse sampling profiler never spins, even when verse.SamplingProfiler.PreciseTiming asks it to. False by default on Linux."), ECVF_Default);
TAutoConsoleVariable<int32> CVarSamplingProfilerIntervalJitterPercent(TEXT("verse.SamplingProfiler.IntervalJitterPercent"), 10, TEXT("Each Verse sampling profiler interval is drawn uniformly within this percentage either side of verse.SamplingProfiler.IntervalUs. 0..50."), ECVF_Default);
TAutoConsoleVariable<int32> CVarSamplingProfilerSpinWindowUs(TEXT("verse.SamplingProfiler.SpinWindowUs"), PLATFORM_WINDOWS ? 500 : 150, TEXT("With verse.SamplingProfiler.PreciseTiming, how long before each request the Verse sampling profiler stops sleeping and spins, in microseconds. Must cover how late a sleep wakes. Waits shorter than the window spin throughout."), ECVF_Default);
#if PLATFORM_LINUX
TAutoConsoleVariable<bool> CVarSamplingProfilerMinimizeTimerSlack(TEXT("verse.SamplingProfiler.MinimizeTimerSlack"), false, TEXT("When true, the Verse sampling profiler's thread sets its Linux timer slack to 1 ns, so its waits end on their due time instead of up to 50 us later. Applied before the next request."), ECVF_Default);
#endif

#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)

// Map removal is landing in pieces, so it stays off outside of tests until every case works. Delete
// this once its does
TAutoConsoleVariable<bool> CVarEnableMapRemoval(TEXT("verse.EnableMapRemoval"), false, TEXT("When true, `set Map[Key] : false` removes a key from a map. Off until every removal case is supported."), ECVF_Default);

TAutoConsoleVariable<bool> CVarUseDynamicSubobjectInstancing(TEXT("verse.UseDynamicSubobjectInstancing"), true, TEXT("If true, Verse classes compiled with dynamic reference support will use dynamic subobject instancing."), ECVF_Default);
TAutoConsoleVariable<bool> CVarEnableAssetClassRedirectors(TEXT("verse.EnableAssetClassRedirectors"), false, TEXT("If true, asset class aliases will be added to the list of redirectors for their package."), ECVF_Default);
TAutoConsoleVariable<bool> CVarFullyQualifyModulesInManifest(TEXT("verse.FullyQualifyModulesInManifest"), true, TEXT("If true, modules in the manifest will be fully qualified."), ECVF_Default);
/** Fallback to legacy behaviour */
TAutoConsoleVariable<bool> CVarForceCompileFramework(TEXT("verse.ForceCompileFramework"), WITH_VERSE_VM, TEXT("When true, compile framework packages from source instead of loading cooked packages."), ECVF_Default);

TAutoConsoleVariable<bool> CVarBreakOnVerseRuntimeError(TEXT("verse.Diagnostics.BreakOnVerseRuntimeError"), false, TEXT("If set to `true`, will break into the debugger on encountering a Verse runtime error."));

TAutoConsoleVariable<int32> CVarTruncatedCallstackMaxDepth(TEXT("Verse.Diagnostics.TruncatedCallstackMaxDepth"), 18, TEXT("If we're taking a truncated Callstack, this is the max depth of the callstack."));

TAutoConsoleVariable<bool> CVarPersistenceAcceptAnyVoidValue(TEXT("verse.Persistence.AcceptAnyVoidValue"), true, TEXT("When true, persisted `void` values load from any stored JSON value. VerseVM writes the value that was converted to void (e.g. `false`) and BPVM writes \"EVerseTrue::Value\"; rejecting either fails the player's whole persisted entry."), ECVF_Default);
} // namespace Verse
