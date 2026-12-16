// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerbTypes.h"
#include "VerbFilter.generated.h"

#define UE_API VERB_API

/** Message test for filter listeners. One instance may be evaluated for many listeners, so do not keep per-call state. */
USTRUCT(MinimalAPI)
struct FVerbFilter
{
	GENERATED_BODY()
	
	virtual ~FVerbFilter() = default;
	
	/** True if the callback should run for this message (the resolved native message). Default: true */
	UE_API virtual bool Evaluate(const TConstStructView<FVerbMessageBase>& MessageData) const;
	/** The delta: the number passed to the listener callback as its third argument. Called only after Evaluate returns true. Default: 1.0 */
	UE_API virtual double GetDelta(const TConstStructView<FVerbMessageBase>& MessageData) const;
};

#undef UE_API