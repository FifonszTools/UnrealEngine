// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "CatchupFixedRateCustomTimeStep.h"
#include "Engine/Engine.h"
#include "Engine/EngineCustomTimeStep.h"
#include "Engine/SystemTimeTimecodeProvider.h"
#include "Engine/TimecodeProvider.h"
#include "Estimation/TimecodeRegressionProvider.h"
#include "Misc/FrameRate.h"
#include "Misc/ScopeExit.h"
#include "Templates/Function.h"
#include "TimeManagementBlueprintLibrary.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "Utils/TimeManagementLibraryTestTypes.h"

namespace UE::TimeManagement::Tests::Private
{
	/** Runs a library call the way a script does, and returns the message of the script error it raised, empty when it raised none. */
	FString GetRaisedScriptError(TFunction<void()> Call)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	/** Whether the engine runs a custom time step, or a timecode provider other than its default one. The tests replace both, which would end a session in use. */
	bool IsEngineTimeInUse()
	{
		const UTimecodeProvider* TimecodeProvider = GEngine->GetTimecodeProvider();
		return GEngine->GetCustomTimeStep() != nullptr || (TimecodeProvider && TimecodeProvider->GetClass() != USystemTimeTimecodeProvider::StaticClass());
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTimeManagementLibraryTimecodeProviderTest, "System.Core.Time.Library.EngineTimecodeProvider", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTimeManagementLibraryTimecodeProviderTest::RunTest(const FString& Parameters)
{
	using namespace UE::TimeManagement::Tests::Private;

	if (!GEngine)
	{
		AddError(TEXT("There is no engine."));
		return false;
	}

	if (IsEngineTimeInUse())
	{
		AddInfo(TEXT("Skipped: the engine runs a custom time step or a timecode provider of its own, which this test would replace."));
		return true;
	}

	UTimecodeProvider* const PreviousProvider = GEngine->GetTimecodeProvider();
	ON_SCOPE_EXIT
	{
		GEngine->SetTimecodeProvider(PreviousProvider);
	};

	UTimeManagementLibraryTestTimecodeProvider* Provider = NewObject<UTimeManagementLibraryTestTimecodeProvider>(GetTransientPackage());
	UTimeManagementLibraryTestTimecodeProvider* FailingProvider = NewObject<UTimeManagementLibraryTestTimecodeProvider>(GetTransientPackage());
	FailingProvider->bInitializeResult = false;

	// A raise is also logged, so it is declared to keep the run free of unexpected errors.
	AddExpectedErrorPlain(TEXT("could not be initialized"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("The engine has no timecode provider to reinitialize."), EAutomationExpectedErrorFlags::Contains, 1);

	TestEqual(TEXT("The library returns the provider of the engine"), UTimeManagementBlueprintLibrary::GetEngineTimecodeProvider(), PreviousProvider);

	FString RaisedError = GetRaisedScriptError([Provider]() { UTimeManagementBlueprintLibrary::SetEngineTimecodeProvider(Provider); });
	TestTrue(TEXT("Setting a provider that initializes raises nothing"), RaisedError.IsEmpty());
	TestTrue(TEXT("The provider set is the provider of the engine"), GEngine->GetTimecodeProvider() == Provider);
	TestTrue(TEXT("The provider set is the one the library returns"), UTimeManagementBlueprintLibrary::GetEngineTimecodeProvider() == Provider);
	TestEqual(TEXT("The provider set is initialized once"), Provider->NumInitializeCalls, 1);

	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::ReinitializeEngineTimecodeProvider(); });
	TestTrue(TEXT("Reinitializing the provider raises nothing"), RaisedError.IsEmpty());
	TestEqual(TEXT("Reinitializing shuts the provider down"), Provider->NumShutdownCalls, 1);
	TestEqual(TEXT("Reinitializing initializes the provider again"), Provider->NumInitializeCalls, 2);

	RaisedError = GetRaisedScriptError([FailingProvider]() { UTimeManagementBlueprintLibrary::SetEngineTimecodeProvider(FailingProvider); });
	TestTrue(TEXT("Setting a provider that does not initialize raises with its name"), RaisedError.Contains(FailingProvider->GetName()));
	TestEqual(TEXT("The provider that was replaced is shut down"), Provider->NumShutdownCalls, 2);
	TestTrue(TEXT("The provider that did not initialize stays the provider of the engine"), GEngine->GetTimecodeProvider() == FailingProvider);

	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::SetEngineTimecodeProvider(nullptr); });
	TestTrue(TEXT("Removing the provider raises nothing"), RaisedError.IsEmpty());
	TestTrue(TEXT("The engine has no provider once it is removed"), GEngine->GetTimecodeProvider() == nullptr);
	TestEqual(TEXT("A provider that did not initialize is not shut down"), FailingProvider->NumShutdownCalls, 0);

	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::ReinitializeEngineTimecodeProvider(); });
	TestTrue(TEXT("Reinitializing raises when the engine has no provider"), RaisedError.Contains(TEXT("no timecode provider")));

	// A script can make a regression provider and cannot give it the provider it wraps.
	UTimecodeRegressionProvider* RegressionProvider = NewObject<UTimecodeRegressionProvider>(GetTransientPackage());
	RegressionProvider->SetIsAutoDetected(true);
	TestFalse(TEXT("A regression provider that wraps no provider is not auto-detected"), RegressionProvider->IsAutoDetected());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTimeManagementLibraryCustomTimeStepTest, "System.Core.Time.Library.EngineCustomTimeStep", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTimeManagementLibraryCustomTimeStepTest::RunTest(const FString& Parameters)
{
	using namespace UE::TimeManagement::Tests::Private;

	if (!GEngine)
	{
		AddError(TEXT("There is no engine."));
		return false;
	}

	if (IsEngineTimeInUse())
	{
		AddInfo(TEXT("Skipped: the engine runs a custom time step or a timecode provider of its own, which this test would replace."));
		return true;
	}

	// The time steps are set and removed within this call, so the engine never ticks with one of them.
	ON_SCOPE_EXIT
	{
		GEngine->SetCustomTimeStep(nullptr);
	};

	UTimeManagementLibraryTestGenlockedTimeStep* TimeStep = NewObject<UTimeManagementLibraryTestGenlockedTimeStep>(GetTransientPackage());
	UTimeManagementLibraryTestGenlockedTimeStep* FailingTimeStep = NewObject<UTimeManagementLibraryTestGenlockedTimeStep>(GetTransientPackage());
	FailingTimeStep->bInitializeResult = false;
	UCatchupFixedRateCustomTimeStep* NotGenlockedTimeStep = NewObject<UCatchupFixedRateCustomTimeStep>(GetTransientPackage());

	// A raise is also logged, so it is declared to keep the run free of unexpected errors.
	AddExpectedErrorPlain(TEXT("could not be initialized"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("is not a genlocked custom time step"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("The engine has no custom time step"), EAutomationExpectedErrorFlags::Contains, 2);

	FString RaisedError = GetRaisedScriptError([TimeStep]() { UTimeManagementBlueprintLibrary::SetEngineCustomTimeStep(TimeStep); });
	TestTrue(TEXT("Setting a time step that initializes raises nothing"), RaisedError.IsEmpty());
	TestTrue(TEXT("The time step set is the time step of the engine"), GEngine->GetCustomTimeStep() == TimeStep);
	TestEqual(TEXT("The time step set is initialized once"), TimeStep->NumInitializeCalls, 1);
	TestTrue(TEXT("The state is the state of the time step set"), UTimeManagementBlueprintLibrary::GetCustomTimeStepSynchronizationState() == ECustomTimeStepSynchronizationState::Synchronized);

	FGenlockSyncInfo SyncInfo;
	RaisedError = GetRaisedScriptError([&SyncInfo]() { SyncInfo = UTimeManagementBlueprintLibrary::GetGenlockSyncInfo(); });
	TestTrue(TEXT("Reading the sync counts of a genlocked time step raises nothing"), RaisedError.IsEmpty());
	TestTrue(TEXT("The sync rate is the one of the time step"), SyncInfo.SyncRate == FFrameRate(48, 1));
	TestTrue(TEXT("The sync counts are reported valid"), SyncInfo.bIsLastSyncDataValid);
	TestEqual(TEXT("The last sync count is the one of the time step"), SyncInfo.LastSyncCountDelta, UTimeManagementLibraryTestGenlockedTimeStep::LastSyncCountDelta);
	TestEqual(TEXT("The expected sync count is the sync rate over the frame rate"), SyncInfo.ExpectedSyncCountDelta, 2u);

	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::ReinitializeEngineCustomTimeStep(); });
	TestTrue(TEXT("Reinitializing the time step raises nothing"), RaisedError.IsEmpty());
	TestEqual(TEXT("Reinitializing shuts the time step down"), TimeStep->NumShutdownCalls, 1);
	TestEqual(TEXT("Reinitializing initializes the time step again"), TimeStep->NumInitializeCalls, 2);

	RaisedError = GetRaisedScriptError([FailingTimeStep]() { UTimeManagementBlueprintLibrary::SetEngineCustomTimeStep(FailingTimeStep); });
	TestTrue(TEXT("Setting a time step that does not initialize raises with its name"), RaisedError.Contains(FailingTimeStep->GetName()));
	TestEqual(TEXT("The time step that was replaced is shut down"), TimeStep->NumShutdownCalls, 2);
	TestTrue(TEXT("The time step that did not initialize stays the time step of the engine"), GEngine->GetCustomTimeStep() == FailingTimeStep);

	RaisedError = GetRaisedScriptError([NotGenlockedTimeStep]() { UTimeManagementBlueprintLibrary::SetEngineCustomTimeStep(NotGenlockedTimeStep); });
	TestTrue(TEXT("Setting a time step that is not genlocked raises nothing"), RaisedError.IsEmpty());
	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::GetGenlockSyncInfo(); });
	TestTrue(TEXT("Reading the sync counts raises with the name of a time step that is not genlocked"), RaisedError.Contains(NotGenlockedTimeStep->GetName()));

	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::SetEngineCustomTimeStep(nullptr); });
	TestTrue(TEXT("Removing the time step raises nothing"), RaisedError.IsEmpty());
	TestTrue(TEXT("The engine has no time step once it is removed"), GEngine->GetCustomTimeStep() == nullptr);
	TestTrue(TEXT("The state is closed when the engine has no time step"), UTimeManagementBlueprintLibrary::GetCustomTimeStepSynchronizationState() == ECustomTimeStepSynchronizationState::Closed);

	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::ReinitializeEngineCustomTimeStep(); });
	TestTrue(TEXT("Reinitializing raises when the engine has no time step"), RaisedError.Contains(TEXT("no custom time step")));
	RaisedError = GetRaisedScriptError([]() { UTimeManagementBlueprintLibrary::GetGenlockSyncInfo(); });
	TestTrue(TEXT("Reading the sync counts raises when the engine has no time step"), RaisedError.Contains(TEXT("no custom time step")));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
