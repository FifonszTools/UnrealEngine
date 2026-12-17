// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectBase.h"
#include "TestRunner.h"

#include <catch2/catch_test_macros.hpp>
#define UE_MAINLOOP_PROJECT_STEPS 0
#include "MainLoopSteps.inl"

namespace UE::MainLoop
{

// Starts and stops the process, which can be done once, so this is the only test of its target.
TEST_CASE("MainLoop::Process::UObjectRegistration", "[MainLoop][Process]")
{
	FContext Context;
	{
		const FOutputDeviceError* BroadcastError = nullptr;
		const FFeedbackContext* BroadcastWarn = nullptr;
		const FDelegateHandle Handle = FCoreDelegates::OnOutputDevicesInit.AddLambda([&]
		{
			BroadcastError = GError;
			BroadcastWarn = GWarn;
		});

		FLoop Loop(Context);
		Loop.Add(GetProcessSteps());
		Loop.Add(GetCoreSteps());
		Loop.Add(GetCoreUObjectSteps());
		Loop.Add(GetApplicationSteps());
		Loop.Require({ Steps::UObjectRegistration, Steps::Application });
		REQUIRE(Loop.Init());
		FCoreDelegates::OnOutputDevicesInit.Remove(Handle);
		CHECK(BroadcastError == FPlatformApplicationMisc::GetErrorOutputDevice());
		CHECK(BroadcastWarn == FPlatformApplicationMisc::GetFeedbackContext());
		CHECK(GError == BroadcastError);
		CHECK(GWarn == BroadcastWarn);
		CHECK(GConfig != nullptr);
		CHECK(UObjectInitialized());
		CHECK(!GUObjectArray.IsOpenForDisregardForGC());
		CHECK(UObject::StaticClass()->GetDefaultObject() != nullptr);
	}
	CHECK(GConfig == nullptr);
	CHECK(!Context.IsExitRequested());
}

// A program without an engine ticks package loading in its frame, or the last package it loaded is never cleaned up.
TEST_CASE("MainLoop::AsyncLoadingStepTable", "[MainLoop][AsyncLoading]")
{
	int32 NumUpdateSteps = 0;
	for (const FStep& Step : GetAsyncLoadingSteps())
	{
		if (Step.Id == Steps::AsyncLoading && Step.Phase == EPhase::Update)
		{
			CHECK(Step.Function != nullptr);
			bool bAfterCoreTicker = false;
			for (const FStepId& After : Step.After)
			{
				bAfterCoreTicker |= After == Steps::CoreTicker;
			}
			CHECK(bAfterCoreTicker);
			// It has no init step to wait for, so it takes part in any loop that adds the table.
			CHECK(Step.Requires.Num == 0);
			++NumUpdateSteps;
		}
	}
	CHECK(NumUpdateSteps == 1);
}

} // namespace UE::MainLoop

LLT_MAIN
