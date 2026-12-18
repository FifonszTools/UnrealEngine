// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AudioMixerDevice.h"
#include "AudioMixerSubmix.h"
#include "AudioThread.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Misc/Guid.h"
#include "Sound/SoundSubmix.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

BEGIN_DEFINE_SPEC(
	FAudioMixerSubmixNamesSpec,
	TEXT("Audio.Mixer.MixerSubmix.Names"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	Audio::FMixerDevice* MixerDevice = nullptr;
	TStrongObjectPtr<USoundSubmix> Submix;
	FTSTicker::FDelegateHandle WaitHandle;

	struct FSubmixNames
	{
		FString Name;
#if UE_AUDIO_PROFILERTRACE_ENABLED
		FString PathName;
#endif // UE_AUDIO_PROFILERTRACE_ENABLED
	};

	static const UObject* FindWorldContext()
	{
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if (Context.World())
			{
				return Context.World();
			}
		}

		return nullptr;
	}

	// Registration and re-init are queued for the audio thread when it runs.
	static void FlushAudioThread()
	{
		FAudioCommandFence Fence;
		Fence.BeginFence();
		Fence.Wait();
	}

	Audio::FMixerSubmixPtr GetInstance() const
	{
		return MixerDevice ? MixerDevice->GetSubmixInstance(Submix.Get()).Pin() : nullptr;
	}

	void Register()
	{
		MixerDevice->RegisterSoundSubmix(Submix.Get(), true /* bInit */);
		FlushAudioThread();
	}

	bool RenameSubmix(const TCHAR* InNewName, UObject* InNewOuter)
	{
		return Submix->Rename(InNewName, InNewOuter, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
	}

	// GetName and GetPathName are audio thread only.
	static FSubmixNames ReadNamesOnAudioThread(const Audio::FMixerSubmixPtr& InInstance)
	{
		FSubmixNames Names;
		auto Read = [&Names, InInstance]()
		{
			Names.Name = InInstance->GetName();
#if UE_AUDIO_PROFILERTRACE_ENABLED
			Names.PathName = InInstance->GetPathName();
#endif // UE_AUDIO_PROFILERTRACE_ENABLED
		};

		if (IsInAudioThread())
		{
			Read();
		}
		else
		{
			FAudioThread::RunCommandOnAudioThread(MoveTemp(Read));
			FlushAudioThread();
		}

		return Names;
	}

	// Name updates reach the render thread through the submix command queue, so wait for their result rather than a number of frames.
	void WhenTrue(TFunction<bool()>&& Condition, TFunction<void(bool)>&& Then)
	{
		const double Deadline = FPlatformTime::Seconds() + 5.0;
		WaitHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[Deadline, Condition = MoveTemp(Condition), Then = MoveTemp(Then)](float)
			{
				const bool bMet = Condition();
				if (!bMet && FPlatformTime::Seconds() < Deadline)
				{
					return true;
				}
				Then(bMet);

				return false;
			}));
	}

END_DEFINE_SPEC(FAudioMixerSubmixNamesSpec)

void FAudioMixerSubmixNamesSpec::Define()
{
	BeforeEach([this]()
	{
		const UObject* const WorldContext = FindWorldContext();
		TestNotNull(TEXT("World context"), WorldContext);
		MixerDevice = Audio::FMixerDevice::GetFromWorldContext(WorldContext);
		Submix.Reset(NewObject<USoundSubmix>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USoundSubmix::StaticClass(), TEXT("SubmixNamesSpec"))));
		if (MixerDevice)
		{
			Register();
		}
	});

	AfterEach([this]()
	{
		FTSTicker::RemoveTicker(WaitHandle);
		if (MixerDevice)
		{
			MixerDevice->UnregisterSoundSubmix(Submix.Get(), false /* bReparentChildren */);
			FlushAudioThread();
		}
		Submix.Reset();
	});

	Describe(TEXT("GetName"), [this]()
	{
		It(TEXT("updates after a rename and re-init"), [this]()
		{
			if (!MixerDevice)
			{
				AddInfo(TEXT("No audio device; skipping."));
				return;
			}

			const FString NewName = MakeUniqueObjectName(GetTransientPackage(), USoundSubmix::StaticClass(), TEXT("SubmixNamesSpecRenamed")).ToString();
			TestTrue(TEXT("Rename succeeded"), RenameSubmix(*NewName, nullptr));
			Register();

			const Audio::FMixerSubmixPtr Instance = GetInstance();
			if (!TestTrue(TEXT("Submix instance exists"), Instance.IsValid()))
			{
				return;
			}

			TestEqual(TEXT("GetName"), ReadNamesOnAudioThread(Instance).Name, Submix->GetName());
		});
	});

#if UE_AUDIO_PROFILERTRACE_ENABLED
	Describe(TEXT("GetPathName"), [this]()
	{
		It(TEXT("updates after a rename and re-init"), [this]()
		{
			if (!MixerDevice)
			{
				AddInfo(TEXT("No audio device; skipping."));
				return;
			}

			const FString NewName = MakeUniqueObjectName(GetTransientPackage(), USoundSubmix::StaticClass(), TEXT("SubmixNamesSpecRenamed")).ToString();
			TestTrue(TEXT("Rename succeeded"), RenameSubmix(*NewName, nullptr));
			Register();

			const Audio::FMixerSubmixPtr Instance = GetInstance();
			if (!TestTrue(TEXT("Submix instance exists"), Instance.IsValid()))
			{
				return;
			}

			TestEqual(TEXT("GetPathName"), ReadNamesOnAudioThread(Instance).PathName, Submix->GetPathName());
		});

		It(TEXT("updates after a move to another package with the same name"), [this]()
		{
			if (!MixerDevice)
			{
				AddInfo(TEXT("No audio device; skipping."));
				return;
			}

			const FString OldName = Submix->GetName();
			const FString OldPathName = Submix->GetPathName();
			UPackage* const NewPackage = CreatePackage(*FString::Printf(TEXT("/Temp/SubmixNamesSpec_%s"), *FGuid::NewGuid().ToString()));
			TestTrue(TEXT("Rename succeeded"), RenameSubmix(*OldName, NewPackage));
			Register();

			const Audio::FMixerSubmixPtr Instance = GetInstance();
			if (!TestTrue(TEXT("Submix instance exists"), Instance.IsValid()))
			{
				return;
			}

			const FSubmixNames Names = ReadNamesOnAudioThread(Instance);
			TestNotEqual(TEXT("GetPathName changed"), Names.PathName, OldPathName);
			TestEqual(TEXT("GetPathName"), Names.PathName, Submix->GetPathName());
			TestEqual(TEXT("GetName"), Names.Name, OldName);
		});
	});

	Describe(TEXT("GetTraceId"), [this]()
	{
		LatentIt(TEXT("updates after a rename and re-init"), [this](const FDoneDelegate& Done)
		{
			if (!MixerDevice)
			{
				AddInfo(TEXT("No audio device; skipping."));
				Done.Execute();
				return;
			}

			const FString NewName = MakeUniqueObjectName(GetTransientPackage(), USoundSubmix::StaticClass(), TEXT("SubmixNamesSpecRenamed")).ToString();
			TestTrue(TEXT("Rename succeeded"), RenameSubmix(*NewName, nullptr));
			Register();

			const Audio::FMixerSubmixPtr Instance = GetInstance();
			if (!TestTrue(TEXT("Submix instance exists"), Instance.IsValid()))
			{
				Done.Execute();
				return;
			}

			const uint32 ExpectedTraceId = GetTypeHash(Submix->GetPathName());
			WhenTrue([Instance, ExpectedTraceId]()
				{
					return Instance->GetTraceId() == ExpectedTraceId;
				},
				[this, Done](bool bMet)
				{
					TestTrue(TEXT("Trace id matches the renamed path"), bMet);
					Done.Execute();
				});
		});

		LatentIt(TEXT("keeps its value on a re-init without a rename"), [this](const FDoneDelegate& Done)
		{
			if (!MixerDevice)
			{
				AddInfo(TEXT("No audio device; skipping."));
				Done.Execute();
				return;
			}

			const Audio::FMixerSubmixPtr Instance = GetInstance();
			if (!TestTrue(TEXT("Submix instance exists"), Instance.IsValid()))
			{
				Done.Execute();
				return;
			}

			const uint32 ExpectedTraceId = GetTypeHash(Submix->GetPathName());
			TestEqual(TEXT("Trace id after first init"), Instance->GetTraceId(), ExpectedTraceId);
			Register();

			const double ReadySeconds = FPlatformTime::Seconds() + 0.25;
			WhenTrue([ReadySeconds]()
				{
					return FPlatformTime::Seconds() >= ReadySeconds;
				},
				[this, Done, Instance, ExpectedTraceId](bool)
				{
					TestEqual(TEXT("Trace id after re-init"), Instance->GetTraceId(), ExpectedTraceId);
					Done.Execute();
				});
		});
	});
#endif // UE_AUDIO_PROFILERTRACE_ENABLED
}

#endif // WITH_DEV_AUTOMATION_TESTS
