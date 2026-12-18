// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "Math/RandomStream.h"
#endif // WITH_VERSE_VM

namespace Verse
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
const TArray<FString>& GetTraceFuncList();

extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarTrace;
extern COREUOBJECT_API TAutoConsoleVariable<FString> CVarTraceFuncList;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarTraceSkipModuleTopLevel;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarTraceSingleStep;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarDumpBytecode;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarDumpBytecodeAsCFG;
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarHeapMinimumTrigger;
extern COREUOBJECT_API FAutoConsoleVariableRef CVarConcurrentPostMarking;
namespace BytecodeRegisterAllocation
{
enum EBytecodeRegisterAllocation : int32
{
	Off = 0,
	SetLiveRanges = 1,
	AllocateRegisters = 2
};
} // namespace BytecodeRegisterAllocation
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarBytecodeRegisterAllocation;
extern COREUOBJECT_API FAutoConsoleVariableRef CVarUObjectProbability;
extern COREUOBJECT_API FAutoConsoleVariableRef CVarUObjectLeniency;
extern COREUOBJECT_API FRandomStream RandomUObjectProbability;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarEnableVerseUnions;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarEnableReactiveProgramming;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarEnableFunctionReport;

extern COREUOBJECT_API bool GAlwaysAllocateHeapFrames;
extern COREUOBJECT_API bool GConcurrentPostMarking;
extern COREUOBJECT_API bool GUObjectLeniency;
extern COREUOBJECT_API float GUObjectProbability;
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarSamplingProfilerIntervalUs;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarSamplingProfilerPreciseTiming;
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarSamplingProfilerMinIntervalUs;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarSamplingProfilerAllowPreciseTiming;
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarSamplingProfilerIntervalJitterPercent;
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarSamplingProfilerSpinWindowUs;
#if PLATFORM_LINUX
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarSamplingProfilerMinimizeTimerSlack;
#endif
#endif // WITH_VERSE_VM

extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarEnableMapRemoval;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarUseDynamicSubobjectInstancing;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarEnableAssetClassRedirectors;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarFullyQualifyModulesInManifest;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarForceCompileFramework;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarBreakOnVerseRuntimeError;
extern COREUOBJECT_API TAutoConsoleVariable<int32> CVarTruncatedCallstackMaxDepth;
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarPersistenceAcceptAnyVoidValue;
} // namespace Verse
