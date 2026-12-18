// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "AsyncFunctionResult/AsyncFunctionResultVoid.h"
#include "AudioDeviceManager.h"
#include "AudioInsightsQuerySubsystem.h"
#include "AudioInsightsTimingViewExtender.h"
#include "Blueprint/BlueprintExceptionInfo.h"
#include "Cache/AudioInsightsCacheManager.h"
#include "Editor.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/FileManager.h"
#include "IAudioInsightsEditorModule.h"
#include "IAudioInsightsModule.h"
#include "Math/NumericLimits.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "UObject/Script.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Audio::Insights::QuerySubsystemTestsPrivate
{
	// Calls the UFunction through ProcessEvent so RaiseScriptError has a script frame to report into. Returns the raised message, empty if none.
	// InReadParams sees the parameters, return value included, after the call.
	FString CallCapturingScriptError(UObject* InObject, const FName InFunctionName, TFunctionRef<void(UFunction&, uint8*)> InSetParams = [](UFunction&, uint8*) {}, TFunctionRef<void(UFunction&, const uint8*)> InReadParams = [](UFunction&, const uint8*) {})
	{
		UFunction* const Function = InObject->FindFunctionChecked(InFunctionName);

		// One byte minimum so functions without parameters (e.g. StopAnalysis) still get a valid buffer; InitializeStruct checks for null
		TArray<uint8> Params;
		Params.SetNumZeroed(FMath::Max<int32>(Function->ParmsSize, 1));
		
		Function->InitializeStruct(Params.GetData());
		
		InSetParams(*Function, Params.GetData());

		FString Error;
		{
			FScopedClaimScriptException Claim;
			const FDelegateHandle Handle = FBlueprintCoreDelegates::OnScriptException.AddLambda([&Error](const UObject*, const FFrame&, const FBlueprintExceptionInfo& InInfo)
			{
				Error = InInfo.GetDescription().ToString();
			});

			InObject->ProcessEvent(Function, Params.GetData());

			FBlueprintCoreDelegates::OnScriptException.Remove(Handle);
		}

		InReadParams(*Function, Params.GetData());

		Function->DestroyStruct(Params.GetData());

		return Error;
	}

	void SetDoubleParam(UFunction& InFunction, uint8* InParams, const FName InName, const double InValue)
	{
		const FDoubleProperty* const Property = CastFieldChecked<FDoubleProperty>(InFunction.FindPropertyByName(InName));
		Property->SetPropertyValue_InContainer(InParams, InValue);
	}

	void SetTimeRangeParams(UFunction& InFunction, uint8* InParams, const double InStartTime, const double InEndTime)
	{
		SetDoubleParam(InFunction, InParams, TEXT("StartTime"), InStartTime);
		SetDoubleParam(InFunction, InParams, TEXT("EndTime"), InEndTime);
	}

	// Not every filter derives from FAudioInsightsQueryFilter (e.g. FAudioInsightsOutputLoudnessFilter), so DeviceId is found by name
	void SetFilterDeviceIdParam(UFunction& InFunction, uint8* InParams, const int64 InDeviceId)
	{
		const FStructProperty* const FilterProperty = CastFieldChecked<FStructProperty>(InFunction.FindPropertyByName(TEXT("Filter")));
		const FInt64Property* const DeviceIdProperty = CastFieldChecked<FInt64Property>(FilterProperty->Struct->FindPropertyByName(TEXT("DeviceId")));

		DeviceIdProperty->SetPropertyValue_InContainer(FilterProperty->ContainerPtrToValuePtr<void>(InParams), InDeviceId);
	}

	// A reversed time range and an unknown device, on whichever of these the function takes
	void SetInvalidArgumentParams(UFunction& InFunction, uint8* InParams)
	{
		if (InFunction.FindPropertyByName(TEXT("StartTime")))
		{
			SetTimeRangeParams(InFunction, InParams, 2.0, 1.0);
		}

		if (InFunction.FindPropertyByName(TEXT("Filter")))
		{
			SetFilterDeviceIdParam(InFunction, InParams, -2);
		}
	}

	bool IsErrorFrom(const FString& InError, const FName InFunctionName, const TCHAR* InReason)
	{
		return InError.StartsWith(InFunctionName.ToString() + TEXT(": ")) && InError.Contains(InReason);
	}

	constexpr const TCHAR* TestFunctionName = TEXT("TestFunction");

	// Owns the tab permission list entry that hides the Audio Insights tab, so the tests remove only their own entry
	const FName TestPermissionOwner = "AudioInsightsQuerySubsystemTests";

	// Every hub method that needs trace analysis running
	TArray<FName> GetAnalysisQueryNames()
	{
		return
		{
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetTimeInfo),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, PauseCache),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, StopCache),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, ResumeCache),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, SaveCacheSnapshot),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, AddBookmark),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindBookmarks),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSounds),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetSoundHistory),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindVirtualLoops),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetVirtualLoopHistory),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSubmixes),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetSubmixHistory),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindAudioBuses),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetAudioBusHistory),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindOutputLoudness),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetOutputLoudnessHistory),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindAudioEvents),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlow),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlowAtTime),
			GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, StopAnalysis),
		};
	}
} // namespace UE::Audio::Insights::QuerySubsystemTestsPrivate


BEGIN_DEFINE_SPEC(FAudioInsightsQuerySubsystemSpec, "Audio.Insights.Queries.Subsystem", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	UAudioInsightsQuerySubsystem* Subsystem = nullptr;
	bool bAudioInsightsTabOpen = false;

	bool SkipWhereEditorHidesTab();
END_DEFINE_SPEC(FAudioInsightsQuerySubsystemSpec)

// Every hub method refuses before its other checks where the editor hides the tab (UEFN)
bool FAudioInsightsQuerySubsystemSpec::SkipWhereEditorHidesTab()
{
	if (FGlobalTabmanager::Get()->GetTabPermissionList()->PassesFilter(IAudioInsightsEditorModule::AudioInsightsTabId))
	{
		return false;
	}

	AddInfo(TEXT("Skipped: this editor hides the Audio Insights tab."));

	return true;
}

void FAudioInsightsQuerySubsystemSpec::Define()
{
	using namespace UE::Audio::Insights::QuerySubsystemTestsPrivate;

	BeforeEach([this]()
	{
		Subsystem = GEditor ? GEditor->GetEditorSubsystem<UAudioInsightsQuerySubsystem>() : nullptr;
		TestNotNull(TEXT("subsystem"), Subsystem);

		// The script-error tests raise these on purpose and check the captured message themselves, so the logged warnings are not test warnings
		AddExpectedMessagePlain(TEXT("Audio Insights trace analysis is not running"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("must not be later than EndTime"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("No audio device has id"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("Audio is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("Audio Insights isn't available in this editor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("Audio Insights cache has no data yet"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("is outside the cached range"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	});

	Describe("while analysis is not running", [this]()
	{
		It("raises from every query that needs trace data", [this]()
		{
			if (Subsystem == nullptr || Subsystem->IsAnalysisActive())
			{
				AddInfo(TEXT("Skipped: trace analysis is running."));

				return;
			}

			if (SkipWhereEditorHidesTab())
			{
				return;
			}

			for (const FName Query : GetAnalysisQueryNames())
			{
				const FString Error = CallCapturingScriptError(Subsystem, Query);
				
				TestTrue(FString::Printf(TEXT("%s raises"), *Query.ToString()), IsErrorFrom(Error, Query, TEXT("is not running")));
			}
		});
	});

	Describe("where the editor hides the Audio Insights tab", [this]()
	{
		BeforeEach([this]()
		{
			// Hiding the tab closes it when it's open, which stops its trace
			bAudioInsightsTabOpen = FGlobalTabmanager::Get()->FindExistingLiveTab(IAudioInsightsEditorModule::AudioInsightsTabId).IsValid();
			if (bAudioInsightsTabOpen)
			{
				AddInfo(TEXT("Skipped: hiding the open Audio Insights tab would close it."));

				return;
			}

			FGlobalTabmanager::Get()->GetTabPermissionList()->AddDenyListItem(TestPermissionOwner, IAudioInsightsEditorModule::AudioInsightsTabId);
		});

		AfterEach([]()
		{
			FGlobalTabmanager::Get()->GetTabPermissionList()->UnregisterOwner(TestPermissionOwner);
		});

		It("raises from every hub method before any other check", [this]()
		{
			if (Subsystem == nullptr || bAudioInsightsTabOpen)
			{
				return;
			}

			// StopAnalysis and ResumeCache are ungated, so calling them here could stop a running trace or end a pause
			TArray<FName> Methods = GetAnalysisQueryNames();
			Methods.Remove(GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, StopAnalysis));
			Methods.Remove(GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, ResumeCache));
			Methods.Add(GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetAudioDevices));

			for (const FName Method : Methods)
			{
				const FString Error = CallCapturingScriptError(Subsystem, Method, SetInvalidArgumentParams);

				TestTrue(FString::Printf(TEXT("%s raises"), *Method.ToString()), IsErrorFrom(Error, Method, TEXT("isn't available")));
			}
		});

		It("fails StartAnalysis without starting a trace", [this]()
		{
			if (Subsystem == nullptr || bAudioInsightsTabOpen)
			{
				return;
			}

			const bool bWasAnalysisActive = Subsystem->IsAnalysisActive();
			const UAsyncFunctionResultVoid* const Result = Subsystem->StartAnalysis();

			if (!TestNotNull(TEXT("result"), Result))
			{
				return;
			}

			TestTrue(TEXT("completed"), Result->bIsComplete);
			TestTrue(TEXT("error"), IsErrorFrom(Result->Error, GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, StartAnalysis), TEXT("isn't available")));
			TestEqual(TEXT("analysis state unchanged"), Subsystem->IsAnalysisActive(), bWasAnalysisActive);
		});

		It("still answers IsAnalysisActive", [this]()
		{
			if (Subsystem == nullptr || bAudioInsightsTabOpen)
			{
				return;
			}

			TestTrue(TEXT("no error"), CallCapturingScriptError(Subsystem, GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, IsAnalysisActive)).IsEmpty());
		});

		It("still runs StopAnalysis and ResumeCache", [this]()
		{
			if (Subsystem == nullptr || bAudioInsightsTabOpen)
			{
				return;
			}

			// Runs only while analysis is stopped, so the test can't stop a running trace or end a pause
			if (Subsystem->IsAnalysisActive())
			{
				AddInfo(TEXT("Skipped: trace analysis is running."));

				return;
			}

			const FName Functions[] =
			{
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, StopAnalysis),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, ResumeCache),
			};

			for (const FName Function : Functions)
			{
				const FString Error = CallCapturingScriptError(Subsystem, Function);

				TestTrue(FString::Printf(TEXT("%s reaches its analysis check"), *Function.ToString()), IsErrorFrom(Error, Function, TEXT("is not running")));
			}
		});
	});

	Describe("while analysis is running", [this]()
	{
		It("saves a cache snapshot and returns its path", [this]()
		{
			if (Subsystem == nullptr || !Subsystem->IsAnalysisActive())
			{
				AddInfo(TEXT("Skipped: trace analysis is not running."));

				return;
			}

			if (SkipWhereEditorHidesTab())
			{
				return;
			}

			const FName Function = GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, SaveCacheSnapshot);

			FString FilePath;
			const FString Error = CallCapturingScriptError(Subsystem, Function, [](UFunction&, uint8*) {}, [&FilePath](UFunction& InFunction, const uint8* InParams)
			{
				FilePath = CastFieldChecked<FStrProperty>(InFunction.GetReturnProperty())->GetPropertyValue_InContainer(InParams);
			});

			if (IsErrorFrom(Error, Function, TEXT("has no data yet")))
			{
				AddInfo(TEXT("Skipped: the cache is empty."));

				return;
			}

			TestEqual(TEXT("raised error"), Error, FString());
			TestTrue(TEXT("path ends in .utrace"), FilePath.EndsWith(TEXT(".utrace")));
			TestTrue(TEXT("file exists"), IFileManager::Get().FileExists(*FilePath));

			// The snapshot lands in the user's trace store, so remove it
			if (!FilePath.IsEmpty())
			{
				IFileManager::Get().Delete(*FilePath);
			}
		});

		It("reads the signal flow graph at a time within the cache, ends included, and raises outside it", [this]()
		{
			if (Subsystem == nullptr || !Subsystem->IsAnalysisActive())
			{
				AddInfo(TEXT("Skipped: trace analysis is not running."));

				return;
			}

			if (SkipWhereEditorHidesTab())
			{
				return;
			}

			const FAudioInsightsTimeInfo TimeInfo = Subsystem->GetTimeInfo();
			if (!TimeInfo.bHasCachedData)
			{
				AddInfo(TEXT("Skipped: the cache is empty."));

				return;
			}

			const FName Function = GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlowAtTime);
			auto CallAtTime = [this, Function](const double InTime)
			{
				return CallCapturingScriptError(Subsystem, Function, [InTime](UFunction& InFunction, uint8* InParams)
				{
					SetDoubleParam(InFunction, InParams, TEXT("Time"), InTime);
				});
			};

			TestEqual(TEXT("cache start raises nothing"), CallAtTime(TimeInfo.CacheStartTime), FString());
			TestEqual(TEXT("cache end raises nothing"), CallAtTime(TimeInfo.CacheEndTime), FString());
			TestTrue(TEXT("before the cache raises"), IsErrorFrom(CallAtTime(TimeInfo.CacheStartTime - 10.0), Function, TEXT("is outside the cached range")));
			TestTrue(TEXT("after the cache raises"), IsErrorFrom(CallAtTime(TimeInfo.CacheEndTime + 10.0), Function, TEXT("is outside the cached range")));
		});
	});

	Describe("cache controls", [this]()
	{
		It("pauses and resumes the cache while analysis is running", [this]()
		{
			if (Subsystem == nullptr || !Subsystem->IsAnalysisActive())
			{
				AddInfo(TEXT("Skipped: trace analysis is not running."));

				return;
			}

			if (SkipWhereEditorHidesTab())
			{
				return;
			}

			const FAudioInsightsTimeInfo TimeInfo = Subsystem->GetTimeInfo();

			if (!TimeInfo.bHasCachedData || TimeInfo.bIsCachePaused)
			{
				AddInfo(TEXT("Skipped: the cache has no data yet or is already paused."));

				return;
			}

			UE::Audio::Insights::FAudioInsightsTimingViewExtender& TimingViewExtender = IAudioInsightsModule::GetChecked().GetTimingViewExtender();

			TestTrue(TEXT("paused"), Subsystem->PauseCache().bIsCachePaused);

			int32 NumTimeMarkerChanges = 0;
			const FDelegateHandle Handle = TimingViewExtender.OnTimingViewTimeMarkerChanged.AddLambda([&NumTimeMarkerChanges](double)
			{
				++NumTimeMarkerChanges;
			});

			const FAudioInsightsTimeInfo SecondPauseTimeInfo = Subsystem->PauseCache();

			TimingViewExtender.OnTimingViewTimeMarkerChanged.Remove(Handle);

			TestTrue(TEXT("still paused after a second pause"), SecondPauseTimeInfo.bIsCachePaused);
			TestEqual(TEXT("second pause leaves the held playhead alone"), NumTimeMarkerChanges, 0);

			TestFalse(TEXT("resumed"), Subsystem->ResumeCache().bIsCachePaused);
		});

		It("stops and resumes the cache while analysis is running", [this]()
		{
			if (Subsystem == nullptr || !Subsystem->IsAnalysisActive())
			{
				AddInfo(TEXT("Skipped: trace analysis is not running."));

				return;
			}

			if (SkipWhereEditorHidesTab())
			{
				return;
			}

			const FAudioInsightsTimeInfo TimeInfo = Subsystem->GetTimeInfo();

			if (!TimeInfo.bHasCachedData || TimeInfo.bIsCachePaused)
			{
				AddInfo(TEXT("Skipped: the cache has no data yet or is already paused."));

				return;
			}

			const FAudioInsightsTimeInfo StoppedTimeInfo = Subsystem->StopCache();
			TestTrue(TEXT("paused"), StoppedTimeInfo.bIsCachePaused);
			TestTrue(TEXT("stopped"), StoppedTimeInfo.bIsCacheStopped);

			const FAudioInsightsTimeInfo ResumedTimeInfo = Subsystem->ResumeCache();
			TestFalse(TEXT("not paused after resume"), ResumedTimeInfo.bIsCachePaused);
			TestFalse(TEXT("not stopped after resume"), ResumedTimeInfo.bIsCacheStopped);
		});
	});

	// Tests run sorted by display name, and this Describe name sorts last because it clears the cache the cache controls tests need
	Describe("with an empty cache", [this]()
	{
		It("raises from pause, stop and FindSignalFlowAtTime", [this]()
		{
			if (Subsystem == nullptr || !Subsystem->IsAnalysisActive() || Subsystem->GetTimeInfo().bIsCachePaused)
			{
				AddInfo(TEXT("Skipped: trace analysis is not running or the cache is already paused."));

				return;
			}

			if (SkipWhereEditorHidesTab())
			{
				return;
			}

			// Wipes the live cache; it refills on the next ticks while analysis runs
			IAudioInsightsModule::GetChecked().GetCacheManager().ClearCache();
			TestFalse(TEXT("cache is empty"), Subsystem->GetTimeInfo().bHasCachedData);

			const FName Controls[] =
			{
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, PauseCache),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, StopCache),
			};

			for (const FName Control : Controls)
			{
				const FString Error = CallCapturingScriptError(Subsystem, Control);

				TestTrue(FString::Printf(TEXT("%s raises"), *Control.ToString()), IsErrorFrom(Error, Control, TEXT("has no data yet")));
				TestFalse(FString::Printf(TEXT("%s leaves the cache unpaused"), *Control.ToString()), Subsystem->GetTimeInfo().bIsCachePaused);
			}

			const FName AtTimeQuery = GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlowAtTime);
			TestTrue(TEXT("FindSignalFlowAtTime raises"), IsErrorFrom(CallCapturingScriptError(Subsystem, AtTimeQuery), AtTimeQuery, TEXT("has no data yet")));
		});
	});

	Describe("argument checks", [this]()
	{
		It("raises for a reversed time range before checking analysis", [this]()
		{
			if (Subsystem == nullptr || SkipWhereEditorHidesTab())
			{
				return;
			}

			const FName Queries[] =
			{
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindBookmarks),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetSoundHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetVirtualLoopHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetSubmixHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetAudioBusHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetOutputLoudnessHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindAudioEvents),
			};

			for (const FName Query : Queries)
			{
				const FString Error = CallCapturingScriptError(Subsystem, Query, [](UFunction& InFunction, uint8* InParams)
				{
					SetTimeRangeParams(InFunction, InParams, 2.0, 1.0);
				});

				TestTrue(FString::Printf(TEXT("%s reversed range raises"), *Query.ToString()), IsErrorFrom(Error, Query, TEXT("must not be later")));
			}
		});

		It("raises for an unknown filter device before checking analysis", [this]()
		{
			if (Subsystem == nullptr || SkipWhereEditorHidesTab())
			{
				return;
			}

			const FName Queries[] =
			{
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSounds),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetSoundHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindVirtualLoops),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetVirtualLoopHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSubmixes),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetSubmixHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindAudioBuses),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetAudioBusHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindOutputLoudness),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetOutputLoudnessHistory),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindAudioEvents),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlow),
				GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlowAtTime),
			};

			for (const FName Query : Queries)
			{
				const FString Error = CallCapturingScriptError(Subsystem, Query, [](UFunction& InFunction, uint8* InParams)
				{
					SetFilterDeviceIdParam(InFunction, InParams, -2);
				});

				TestTrue(FString::Printf(TEXT("%s unknown device raises"), *Query.ToString()), IsErrorFrom(Error, Query, TEXT("No audio device")));
			}
		});

		// RaiseScriptError is silent without a script frame, so the helpers are checked through their return value.
		It("rejects unknown device ids and accepts INDEX_NONE", [this]()
		{
			if (Subsystem == nullptr)
			{
				return;
			}

			TestTrue(TEXT("INDEX_NONE"), Subsystem->RequireKnownDevice(TestFunctionName, INDEX_NONE));

			TestFalse(TEXT("negative"), Subsystem->RequireKnownDevice(TestFunctionName, -2));
			TestFalse(TEXT("above uint32"), Subsystem->RequireKnownDevice(TestFunctionName, static_cast<int64>(MAX_uint32) + 1));
			TestFalse(TEXT("max uint32"), Subsystem->RequireKnownDevice(TestFunctionName, static_cast<int64>(MAX_uint32)));

			if (const FAudioDeviceManager* const DeviceManager = FAudioDeviceManager::Get())
			{
				TestTrue(TEXT("main device"), Subsystem->RequireKnownDevice(TestFunctionName, static_cast<int64>(DeviceManager->GetMainAudioDeviceID())));
			}
		});

		It("accepts ids of devices that do not exist for history, within the device id range", [this]()
		{
			if (Subsystem == nullptr)
			{
				return;
			}

			TestTrue(TEXT("INDEX_NONE"), Subsystem->RequireDeviceIdInRange(TestFunctionName, INDEX_NONE));
			TestTrue(TEXT("max uint32"), Subsystem->RequireDeviceIdInRange(TestFunctionName, static_cast<int64>(MAX_uint32)));

			TestFalse(TEXT("negative"), Subsystem->RequireDeviceIdInRange(TestFunctionName, -2));
			TestFalse(TEXT("above uint32"), Subsystem->RequireDeviceIdInRange(TestFunctionName, static_cast<int64>(MAX_uint32) + 1));
		});

		It("accepts an ordered time range", [this]()
		{
			if (Subsystem == nullptr)
			{
				return;
			}

			TestTrue(TEXT("ordered"), Subsystem->RequireTimeRange(TestFunctionName, 1.0, 2.0));
			TestTrue(TEXT("equal"), Subsystem->RequireTimeRange(TestFunctionName, 2.0, 2.0));

			TestFalse(TEXT("reversed"), Subsystem->RequireTimeRange(TestFunctionName, 2.0, 1.0));
		});
	});

	Describe("audio devices", [this]()
	{
		It("raises when audio is disabled", [this]()
		{
			if (Subsystem == nullptr || SkipWhereEditorHidesTab())
			{
				return;
			}

			if (FAudioDeviceManager::Get())
			{
				AddInfo(TEXT("Skipped: audio is enabled."));

				return;
			}

			const FName Function = GET_FUNCTION_NAME_CHECKED(UAudioInsightsQuerySubsystem, GetAudioDevices);
			const FString Error = CallCapturingScriptError(Subsystem, Function);

			TestTrue(TEXT("GetAudioDevices raises"), IsErrorFrom(Error, Function, TEXT("Audio is disabled")));
		});

		It("lists the main device without needing analysis", [this]()
		{
			if (Subsystem == nullptr || SkipWhereEditorHidesTab())
			{
				return;
			}

			const FAudioDeviceManager* const DeviceManager = FAudioDeviceManager::Get();

			if (DeviceManager == nullptr)
			{
				AddInfo(TEXT("Skipped: no audio device manager."));

				return;
			}

			const TArray<FAudioInsightsAudioDevice> Devices = Subsystem->GetAudioDevices();
			const int64 MainDeviceId = static_cast<int64>(DeviceManager->GetMainAudioDeviceID());
			
			TestNotNull(TEXT("main device listed"), Devices.FindByPredicate([MainDeviceId](const FAudioInsightsAudioDevice& InDevice) { return InDevice.DeviceId == MainDeviceId; }));

			const int32 NumSelected = Devices.FilterByPredicate([](const FAudioInsightsAudioDevice& InDevice) { return InDevice.bIsSelected; }).Num();
			
			TestTrue(TEXT("at most one selected"), NumSelected <= 1);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
