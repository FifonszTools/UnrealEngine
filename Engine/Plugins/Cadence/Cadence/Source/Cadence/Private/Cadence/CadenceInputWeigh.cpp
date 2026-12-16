// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceInputWeigh.h"

#include "Cadence/CadenceSubStepInput.h"
#include "HAL/IConsoleManager.h"

namespace
{
	int32 GCadenceSubStepWeightLevels = 1;
	FAutoConsoleVariableRef CVarCadenceSubStepWeightLevels(
		TEXT("cadence.VariableFrame.SubStepWeightLevels"),
		GCadenceSubStepWeightLevels,
		TEXT("Variable frame, server, with cadence.VariableFrame.SubStepInput. 1 (default): an axis action's parts due in a frame are applied\n")
		TEXT("as one value, the level's time-weighted mean over the frame, so the frame's single tick integrates what the client's frames\n")
		TEXT("did; the level the frame ended on fires after the step. Bool and cumulative actions keep firing per part. 0: per part."),
		ECVF_Default);
}

bool CadenceIsSubStepWeightLevelsEnabled()
{
	return CadenceIsSubStepInputEnabled() && GCadenceSubStepWeightLevels != 0;
}
