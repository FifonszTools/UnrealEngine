// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"
#include "UObject/Script.h"
#include "UObject/UObjectArray.h"

namespace VerseComputationLimitControl
{

inline void SetLoopIterationLimit(const bool bState)
{
	if (bState)
	{
		FBlueprintCoreDelegates::SetScriptMaximumLoopIterations(1000000);
	}
	else
	{
		FBlueprintCoreDelegates::SetScriptMaximumLoopIterations(INT32_MAX);
	}
}

inline void SetRecursionLimit(const bool bState)
{
	static IConsoleVariable* ScriptRecurseLimitCVar =
		IConsoleManager::Get().FindConsoleVariable(TEXT("bp.ScriptRecurseLimit"));
	if (!ScriptRecurseLimitCVar)
	{
		ensureMsgf(false, TEXT("bp.ScriptRecurseLimit console variable not found. Did its name change?"));
		return;
	}

	if (bState)
	{
		ScriptRecurseLimitCVar->Set(2500);
	}
	else
	{
		ScriptRecurseLimitCVar->Set(INT32_MAX);
	}
}

inline void SetHangTimeLimit(const bool bState)
{
	static IConsoleVariable* HangDetectionDuringDebuggingCVar =
		IConsoleManager::Get().FindConsoleVariable(TEXT("verse.HangDetectionDuringDebugging"));
	if (!HangDetectionDuringDebuggingCVar)
	{
		ensureMsgf(false, TEXT("verse.HangDetectionDuringDebugging console variable not found. Did its name change?"));
		return;
	}

	static IConsoleVariable* HangDetectionThresholdCVar =
		IConsoleManager::Get().FindConsoleVariable(TEXT("verse.HangDetectionThresholdSeconds"));
	if (!HangDetectionThresholdCVar)
	{
		ensureMsgf(false, TEXT("verse.HangDetectionThresholdSeconds console variable not found. Did its name change?"));
		return;
	}

	if (bState)
	{
		HangDetectionDuringDebuggingCVar->Set(true);
		HangDetectionThresholdCVar->Set(3.0f);
	}
	else
	{
		HangDetectionDuringDebuggingCVar->Set(false);
		// some arbitrarily high limit that no code will hit unless in an infinte loop / stuck
		HangDetectionThresholdCVar->Set(10000000.0f);
	}
}

inline void SetUObjectLimit(const bool bState)
{
	static IConsoleVariable* RequiredUObjectHeadroomCVar =
		IConsoleManager::Get().FindConsoleVariable(TEXT("verse.RequiredUObjectHeadroom"));
	if (!RequiredUObjectHeadroomCVar)
	{
		ensureMsgf(false, TEXT("verse.RequiredUObjectHeadroom console variable not found. Did its name change?"));
		return;
	}

	if (bState)
	{
		// Leave room for a small number of allocations, so a test can exhaust the UObject limit more quickly.
		constexpr int32 RemainingAllocations = 16 * 1024;
		const int32 Tightened = GUObjectArray.GetObjectArrayEstimatedAvailable() - RemainingAllocations;
		RequiredUObjectHeadroomCVar->Set(FMath::Max(Tightened, RequiredUObjectHeadroomCVar->GetInt()));
	}
	else
	{
		RequiredUObjectHeadroomCVar->Set(*RequiredUObjectHeadroomCVar->GetDefaultValue());
	}
}

inline void SetComputationLimits(const bool bState)
{
	SetLoopIterationLimit(bState);
	SetRecursionLimit(bState);
	SetHangTimeLimit(bState);
}

} // namespace VerseComputationLimitControl