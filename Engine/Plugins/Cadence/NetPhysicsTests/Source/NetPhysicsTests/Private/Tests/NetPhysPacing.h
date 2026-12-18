// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestSettings.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The two async physics pacings a case can run under: the baseline, whose game thread never waits and drops the steps over the cap, and the blocking one, which runs every step. */
namespace UE::NetPhysics::Tests::Pacing
{

enum class EPacing : uint8
{
	NotBlocking,
	Blocking,
};

inline const TCHAR* GetName(EPacing Pacing)
{
	return Pacing == EPacing::Blocking ? TEXT("async physics blocking") : TEXT("async physics not blocking");
}

/** Sets the console variables of the pacing over the baseline of the fixture. */
inline void Apply(FNetPhysFixtureOptions& Options, EPacing Pacing)
{
	if (Pacing != EPacing::Blocking)
	{
		return;
	}
	for (const FNetPhysBaselineCVar& CVar : GetBlockingPacingCVars())
	{
		Options.CVars.Add({ CVar.Name, CVar.Value });
	}
}

} // namespace UE::NetPhysics::Tests::Pacing

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
