// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "Quartz/AudioMixerClockHandle.h"
#include "Quartz/QuartzSubsystem.h"
#include "UObject/Package.h"

BEGIN_DEFINE_SPEC(
	FQuartzSubsystemSpec,
	TEXT("Audio.Quartz.Subsystem"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	UWorld* World = nullptr;
	UQuartzSubsystem* Subsystem = nullptr;
	IConsoleVariable* NoAudioDeviceCVar = nullptr;
	int32 OldNoAudioDeviceValue = 0;
	TArray<FName> CreatedClocks;

	FName NewClockName()
	{
		return CreatedClocks.Add_GetRef(FName(*FString::Printf(TEXT("QuartzSubsystemSpec_%s"), *FGuid::NewGuid().ToString())));
	}

	static FQuartzClockSettings MakeSettings(int32 NumBeats, EQuartzTimeSignatureQuantization BeatType)
	{
		FQuartzClockSettings Settings;
		Settings.TimeSignature.NumBeats = NumBeats;
		Settings.TimeSignature.BeatType = BeatType;
		return Settings;
	}

	void TestTimeSignature(const TCHAR* What, const FQuartzTimeSignature& Actual, int32 NumBeats, EQuartzTimeSignatureQuantization BeatType)
	{
		TestEqual(FString::Printf(TEXT("%s beats per bar"), What), Actual.NumBeats, NumBeats);
		TestEqual(FString::Printf(TEXT("%s beat type"), What), static_cast<int32>(Actual.BeatType), static_cast<int32>(BeatType));
	}

	// RaiseScriptError only reports from inside a script frame, which a direct C++ call doesn't have.
	template <typename CallType>
	FString CaptureRaised(CallType&& Call)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(Forward<CallType>(Call));
		return Capture.GetCapturedMessage();
	}

	void ExpectRaises(const FString& Raised, const TCHAR* FunctionName, const TCHAR* Reason)
	{
		const FString Prefix = FString::Printf(TEXT("UQuartzSubsystem::%s: "), FunctionName);
		TestTrue(FString::Printf(TEXT("'%s' starts with '%s'"), *Raised, *Prefix), Raised.StartsWith(Prefix));
		TestTrue(FString::Printf(TEXT("'%s' says %s"), *Raised, Reason), Raised.Contains(Reason));
	}

END_DEFINE_SPEC(FQuartzSubsystemSpec)

void FQuartzSubsystemSpec::Define()
{
	BeforeEach([this]()
	{
		World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld*/ false);
		World->AddToRoot();
		Subsystem = UQuartzSubsystem::Get(World);
		TestNotNull(TEXT("Quartz subsystem"), Subsystem);
	});

	AfterEach([this]()
	{
		if (Subsystem)
		{
			for (const FName& ClockName : CreatedClocks)
			{
				Subsystem->DeleteClockByName(World, ClockName);
			}
		}
		CreatedClocks.Reset();
		World->RemoveFromRoot();
		World->DestroyWorld(/*bInformEngineOfWorld*/ false);
		World = nullptr;
		Subsystem = nullptr;
	});

	It(TEXT("creates, finds and deletes a clock in a world"), [this]()
	{
		if (!Subsystem)
		{
			return;
		}

		// A test world still falls back to the editor's audio device; keep the clock off it, on the subsystem's own manager.
		IConsoleVariable* SimulateNoAudioDevice = IConsoleManager::Get().FindConsoleVariable(TEXT("au.Quartz.SimulateNoAudioDevice"));
		if (!TestNotNull(TEXT("au.Quartz.SimulateNoAudioDevice"), SimulateNoAudioDevice))
		{
			return;
		}
		const int32 OldSimulateNoAudioDevice = SimulateNoAudioDevice->GetInt();
		SimulateNoAudioDevice->Set(1, ECVF_SetByCode);
		ON_SCOPE_EXIT
		{
			SimulateNoAudioDevice->Set(OldSimulateNoAudioDevice, ECVF_SetByCode);
		};

		const FName ClockName(*FString::Printf(TEXT("QuartzSubsystemSpec_%s"), *FGuid::NewGuid().ToString()));
		UQuartzClockHandle* Created = nullptr;
		UQuartzClockHandle* Found = nullptr;
		const FString Raised = CaptureRaised([this, ClockName, &Created, &Found]()
		{
			Created = Subsystem->CreateNewClock(World, ClockName, FQuartzClockSettings());
			Found = Subsystem->GetHandleForClock(World, ClockName);
		});
		TestEqual(TEXT("Raised error"), Raised, FString());
		TestNotNull(TEXT("Created handle"), Created);
		if (TestNotNull(TEXT("Found handle"), Found))
		{
			TestEqual(TEXT("Found clock name"), Found->GetClockName(), ClockName);
		}
		TestTrue(TEXT("Clock exists"), Subsystem->DoesClockExist(World, ClockName));

		// Removal can be deferred to the clock manager's next update, so only check that deleting doesn't raise.
		TestEqual(TEXT("Raised deleting"), CaptureRaised([this, ClockName]() { Subsystem->DeleteClockByName(World, ClockName); }), FString());
	});

	It(TEXT("raises instead of crashing for a None world context"), [this]()
	{
		if (!Subsystem)
		{
			return;
		}

		const FName ClockName(TEXT("QuartzSubsystemSpecClock"));
		ExpectRaises(CaptureRaised([this, ClockName]() { Subsystem->CreateNewClock(nullptr, ClockName, FQuartzClockSettings()); }), TEXT("CreateNewClock"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this, ClockName]() { Subsystem->DeleteClockByName(nullptr, ClockName); }), TEXT("DeleteClockByName"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]()
		{
			UQuartzClockHandle* Handle = nullptr;
			Subsystem->DeleteClockByHandle(nullptr, Handle);
		}), TEXT("DeleteClockByHandle"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this, ClockName]() { Subsystem->GetHandleForClock(nullptr, ClockName); }), TEXT("GetHandleForClock"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetClockNames(nullptr); }), TEXT("GetClockNames"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this, ClockName]() { Subsystem->GetClockTimeSignature(nullptr, ClockName); }), TEXT("GetClockTimeSignature"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetGameThreadToAudioRenderThreadAverageLatency(nullptr); }), TEXT("GetGameThreadToAudioRenderThreadAverageLatency"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetGameThreadToAudioRenderThreadMinLatency(nullptr); }), TEXT("GetGameThreadToAudioRenderThreadMinLatency"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetGameThreadToAudioRenderThreadMaxLatency(nullptr); }), TEXT("GetGameThreadToAudioRenderThreadMaxLatency"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetRoundTripAverageLatency(nullptr); }), TEXT("GetRoundTripAverageLatency"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetRoundTripMinLatency(nullptr); }), TEXT("GetRoundTripMinLatency"), TEXT("WorldContextObject must not be None"));
		ExpectRaises(CaptureRaised([this]() { Subsystem->GetRoundTripMaxLatency(nullptr); }), TEXT("GetRoundTripMaxLatency"), TEXT("WorldContextObject must not be None"));
	});

	It(TEXT("raises for a context that isn't in a world, without creating a clock"), [this]()
	{
		if (!Subsystem)
		{
			return;
		}

		const FName ClockName(*FString::Printf(TEXT("QuartzSubsystemSpec_%s"), *FGuid::NewGuid().ToString()));
		const UObject* WorldlessContext = GetTransientPackage();
		ExpectRaises(CaptureRaised([this, WorldlessContext, ClockName]() { Subsystem->CreateNewClock(WorldlessContext, ClockName, FQuartzClockSettings()); }), TEXT("CreateNewClock"), TEXT("isn't in a world"));
		TestFalse(TEXT("Clock created"), Subsystem->DoesClockExist(World, ClockName));
		ExpectRaises(CaptureRaised([this, WorldlessContext, ClockName]() { Subsystem->GetHandleForClock(WorldlessContext, ClockName); }), TEXT("GetHandleForClock"), TEXT("isn't in a world"));
		ExpectRaises(CaptureRaised([this, WorldlessContext]() { Subsystem->GetClockNames(WorldlessContext); }), TEXT("GetClockNames"), TEXT("isn't in a world"));
		ExpectRaises(CaptureRaised([this, WorldlessContext, ClockName]() { Subsystem->GetClockTimeSignature(WorldlessContext, ClockName); }), TEXT("GetClockTimeSignature"), TEXT("isn't in a world"));
	});

	It(TEXT("reads back whether it ticks while the game is paused"), [this]()
	{
		if (!Subsystem)
		{
			return;
		}

		TestFalse(TEXT("Ticks while paused by default"), Subsystem->IsQuartzSubsystemTickableWhenPaused());
		Subsystem->SetQuartzSubsystemTickableWhenPaused(true);
		TestTrue(TEXT("Ticks while paused after enabling"), Subsystem->IsQuartzSubsystemTickableWhenPaused());
		TestTrue(TEXT("IsTickableWhenPaused"), Subsystem->IsTickableWhenPaused());
		Subsystem->SetQuartzSubsystemTickableWhenPaused(false);
		TestFalse(TEXT("Ticks while paused after disabling"), Subsystem->IsQuartzSubsystemTickableWhenPaused());
	});

	It(TEXT("lists a clock on the audio engine's clock manager"), [this]()
	{
		if (!Subsystem)
		{
			return;
		}
		const IConsoleVariable* SimulateNoAudioDeviceCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.Quartz.SimulateNoAudioDevice"));
		if (!World->GetAudioDeviceRaw() || (SimulateNoAudioDeviceCVar && SimulateNoAudioDeviceCVar->GetInt() != 0))
		{
			AddInfo(TEXT("No audio device; the audio engine's clock manager can't be tested."));
			return;
		}

		const FName ClockName = NewClockName();
		TArray<FName> ClockNames;
		FQuartzTimeSignature TimeSignature;
		TestEqual(TEXT("Raised"), CaptureRaised([this, ClockName, &ClockNames, &TimeSignature]()
		{
			Subsystem->CreateNewClock(World, ClockName, MakeSettings(7, EQuartzTimeSignatureQuantization::EighthNote));
			ClockNames = Subsystem->GetClockNames(World);
			TimeSignature = Subsystem->GetClockTimeSignature(World, ClockName);
		}), FString());
		TestTrue(TEXT("Listed"), ClockNames.Contains(ClockName));
		TestTimeSignature(TEXT("7/8"), TimeSignature, 7, EQuartzTimeSignatureQuantization::EighthNote);
	});

	Describe(TEXT("without an audio device"), [this]()
	{
		// A test world still falls back to the editor's audio device; keep clocks off it, on the subsystem's own manager.
		BeforeEach([this]()
		{
			NoAudioDeviceCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.Quartz.SimulateNoAudioDevice"));
			if (TestNotNull(TEXT("au.Quartz.SimulateNoAudioDevice"), NoAudioDeviceCVar))
			{
				OldNoAudioDeviceValue = NoAudioDeviceCVar->GetInt();
				NoAudioDeviceCVar->Set(1, ECVF_SetByCode);
				TestEqual(TEXT("au.Quartz.SimulateNoAudioDevice"), NoAudioDeviceCVar->GetInt(), 1);
			}
		});

		AfterEach([this]()
		{
			if (NoAudioDeviceCVar)
			{
				NoAudioDeviceCVar->Set(OldNoAudioDeviceValue, ECVF_SetByCode);
			}
		});

		It(TEXT("lists its clocks, and drops a deleted one"), [this]()
		{
			if (!Subsystem)
			{
				return;
			}

			const FName First = NewClockName();
			const FName Second = NewClockName();
			Subsystem->CreateNewClock(World, First, FQuartzClockSettings());
			Subsystem->CreateNewClock(World, Second, FQuartzClockSettings(), false, /*bUseAudioEngineClockManager*/ false);

			TArray<FName> ClockNames;
			TestEqual(TEXT("Raised listing"), CaptureRaised([this, &ClockNames]() { ClockNames = Subsystem->GetClockNames(World); }), FString());
			TestTrue(TEXT("First listed"), ClockNames.Contains(First));
			TestTrue(TEXT("Second listed"), ClockNames.Contains(Second));

			Subsystem->DeleteClockByName(World, First);
			ClockNames = Subsystem->GetClockNames(World);
			TestFalse(TEXT("First listed after delete"), ClockNames.Contains(First));
			TestTrue(TEXT("Second listed after deleting First"), ClockNames.Contains(Second));
		});

		It(TEXT("reads a clock's time signature"), [this]()
		{
			if (!Subsystem)
			{
				return;
			}

			const FName CommonTime = NewClockName();
			Subsystem->CreateNewClock(World, CommonTime, FQuartzClockSettings());
			TestTimeSignature(TEXT("4/4"), Subsystem->GetClockTimeSignature(World, CommonTime), 4, EQuartzTimeSignatureQuantization::QuarterNote);

			const FName SevenEight = NewClockName();
			Subsystem->CreateNewClock(World, SevenEight, MakeSettings(7, EQuartzTimeSignatureQuantization::EighthNote));
			TestTimeSignature(TEXT("7/8"), Subsystem->GetClockTimeSignature(World, SevenEight), 7, EQuartzTimeSignatureQuantization::EighthNote);
		});

		It(TEXT("reads the new time signature after the clock's settings are overridden"), [this]()
		{
			if (!Subsystem)
			{
				return;
			}

			const FName ClockName = NewClockName();
			Subsystem->CreateNewClock(World, ClockName, FQuartzClockSettings());
			UQuartzClockHandle* Handle = Subsystem->CreateNewClock(World, ClockName, MakeSettings(3, EQuartzTimeSignatureQuantization::QuarterNote), /*bOverrideSettingsIfClockExists*/ true);
			TestTimeSignature(TEXT("Subsystem"), Subsystem->GetClockTimeSignature(World, ClockName), 3, EQuartzTimeSignatureQuantization::QuarterNote);
			if (TestNotNull(TEXT("Handle"), Handle))
			{
				TestTimeSignature(TEXT("Handle"), Handle->GetTimeSignature(), 3, EQuartzTimeSignatureQuantization::QuarterNote);
			}
		});

		It(TEXT("raises reading the time signature of a clock that doesn't exist"), [this]()
		{
			if (!Subsystem)
			{
				return;
			}

			const FName ClockName = NewClockName();
			ExpectRaises(CaptureRaised([this, ClockName]() { Subsystem->GetClockTimeSignature(World, ClockName); }), TEXT("GetClockTimeSignature"), *FString::Printf(TEXT("no clock named '%s' exists"), *ClockName.ToString()));
		});

		It(TEXT("counts the clock handles subscribed to it"), [this]()
		{
			if (!Subsystem)
			{
				return;
			}

			const int32 NumSubscribersBefore = Subsystem->GetNumSubscribers();
			const FName ClockName = NewClockName();
			UQuartzClockHandle* First = Subsystem->CreateNewClock(World, ClockName, FQuartzClockSettings());
			UQuartzClockHandle* Second = Subsystem->GetHandleForClock(World, ClockName);
			TestNotNull(TEXT("First handle"), First);
			TestNotNull(TEXT("Second handle"), Second);
			TestEqual(TEXT("Subscribers"), Subsystem->GetNumSubscribers(), NumSubscribersBefore + 2);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
