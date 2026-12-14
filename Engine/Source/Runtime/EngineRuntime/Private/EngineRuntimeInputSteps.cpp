// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InputCoreTypes.h"
#include "MainLoopContext.h"
#include "MainLoopStep.h"
#include "MainLoopStepIds.h"

namespace UE::EngineRuntime
{

using namespace UE::MainLoop;

// Fills the key table. Slate fills it too when it starts; without Slate nothing else does, and the key map of the platform
// application needs it. Filling it twice is a no-op.
static void InitKeysStep(FContext&)
{
	EKeys::Initialize();
}

// Nothing loads this module by name, so the step registers without one. The names of the keys are text, and the platform
// application maps its keys to them.
static FAutoStep GInitKeysStep({
	.Id = "EngineRuntime.Keys",
	.Function = InitKeysStep,
	.After = { Steps::TextLocalization },
	.Before = { Steps::PlatformApplication },
}, nullptr);

} // namespace UE::EngineRuntime
