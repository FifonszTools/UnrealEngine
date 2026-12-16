// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "HAL/IConsoleManager.h"
#include "Misc/CoreMisc.h"

namespace Verse
{
VERSENATIVE_API extern bool GLogEpicAuthoredVerseAPICalls; // Reports Verse API from live VKPlay sessions to our data warehouse
VERSENATIVE_API extern FAutoConsoleVariableRef CVarLogEpicAuthoredVerseAPICalls;
                                                                                    
VERSENATIVE_API extern TAutoConsoleVariable<bool> CVarCheckWorldContextForVerseTasks;
VERSENATIVE_API extern TAutoConsoleVariable<bool> CVarCheckAutoRTFMForTaskGroups;

VERSENATIVE_API extern TAutoConsoleVariable<int> CVarPredictsEnabled;

VERSENATIVE_API extern TAutoConsoleVariable<float> CVarPredictsClientLoadRetryDelaySeconds;

VERSENATIVE_API extern TAutoConsoleVariable<float> CVarPredictsClientPerTickBudgetSeconds;
VERSENATIVE_API extern float GPredictsClientHangThresholdSeconds;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsClientHangThresholdSeconds;
VERSENATIVE_API extern int32 GPredictsClientCallMaxLoopIterations;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsClientCallMaxLoopIterations;
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
VERSENATIVE_API extern int32 GPredictsClientCallMaxRecursionDepth;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsClientCallMaxRecursionDepth;
#endif

VERSENATIVE_API extern TAutoConsoleVariable<float> CVarPredictsCircuitBreakerCapacity;
VERSENATIVE_API extern TAutoConsoleVariable<float> CVarPredictsCircuitBreakerLeakRate;

VERSENATIVE_API extern TAutoConsoleVariable<int32> CVarPredictsClientErrorReportMaxUncompressedSize;
VERSENATIVE_API extern TAutoConsoleVariable<int32> CVarPredictsClientErrorReportMaxTextSize;

VERSENATIVE_API extern bool GPredictsTransportUseDataStreams;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsTransportUseDataStreams;
VERSENATIVE_API extern bool GPredictsSendEmptyPayloads;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsSendEmptyPayloads;
VERSENATIVE_API extern float GPredictsEmptyPayloadAfterSeconds;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsEmptyPayloadAfterSeconds;
VERSENATIVE_API extern int32 GPredictsDefinitionsMaxEnqueuedBytes;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsDefinitionsMaxEnqueuedBytes;
VERSENATIVE_API extern int32 GPredictsFieldLaneMaxInlineValueBytes;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneMaxInlineValueBytes;
VERSENATIVE_API extern bool GPredictsFieldLaneCompress;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneCompress;
VERSENATIVE_API extern TAutoConsoleVariable<bool> CVarPredictsFieldLaneColumns;
VERSENATIVE_API extern bool GPredictsFieldLaneCoalesceFrames;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneCoalesceFrames;
VERSENATIVE_API extern int32 GPredictsFieldLaneMaxQueuedFrames;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneMaxQueuedFrames;
VERSENATIVE_API extern int32 GPredictsFieldLaneDebugSkipPassPeriod;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneDebugSkipPassPeriod;
VERSENATIVE_API extern int32 GPredictsFieldLaneDebugSkipPassCount;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneDebugSkipPassCount;
VERSENATIVE_API extern float GPredictsFieldLaneDebugSkipPassChance;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsFieldLaneDebugSkipPassChance;

VERSENATIVE_API extern bool GPredictsCircuitBreakerCutOffServerData;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsCircuitBreakerCutOffServerData;
VERSENATIVE_API extern bool GPredictsEnableWithSplitScreen;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsEnableWithSplitScreen;
VERSENATIVE_API extern float GPredictsCircuitBreakerMinRearmIntervalSeconds;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsCircuitBreakerMinRearmIntervalSeconds;
VERSENATIVE_API extern int32 GPredictsNetBreakerMode;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsNetBreakerMode;
VERSENATIVE_API extern float GPredictsNetBreakerCapacity;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsNetBreakerCapacity;
VERSENATIVE_API extern float GPredictsNetBreakerRearmHealthySeconds;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsNetBreakerRearmHealthySeconds;
VERSENATIVE_API extern int32 GPredictsNetBreakerDebugAssumeOverloadedLink;
VERSENATIVE_API extern FAutoConsoleVariableRef CVarPredictsNetBreakerDebugAssumeOverloadedLink;

/** How the server responds when <predicts> would replicate an object whose native class, or a native ancestor, lacks @predicts_compatible. */
enum class EPredictsNativeClassCompatibilityEnforcement : int32
{
	/** No check. */
	None = 0,
	/** Never replicate the object, and log a warning; fields that reference it reach clients as null. */
	WarnAndIgnoreObject = 1,
	/** As WarnAndIgnoreObject, and also raise a Verse runtime error. */
	RuntimeErrorAndIgnoreObject = 2,
};
/** Value is an EPredictsNativeClassCompatibilityEnforcement. */
VERSENATIVE_API extern TAutoConsoleVariable<int32> CVarPredictsNativeClassCompatibilityEnforcement;
}
