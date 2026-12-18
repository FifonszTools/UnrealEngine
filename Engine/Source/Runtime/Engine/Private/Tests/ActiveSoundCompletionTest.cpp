// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ActiveSound.h"
#include "Audio/ActiveSoundCompletion.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioMixer.h"
#include "AudioThread.h"
#include "Components/AudioComponent.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "Sound/SoundCue.h"
#include "Sound/SoundWaveProcedural.h"
#include "UObject/Package.h"

namespace ActiveSoundCompletionTest
{
	struct FCompletion
	{
		uint64 AudioComponentID = 0;
		bool bFailedToStart = false;
	};

	/** What a test records, and the ids it registered, which it unregisters when it goes. */
	struct FTestState
	{
		TArray<uint64> RegisteredIds;
		TArray<FCompletion> Completions;

		~FTestState()
		{
			for (const uint64 AudioComponentID : RegisteredIds)
			{
				Audio::UnregisterOnActiveSoundComplete(AudioComponentID);
			}
		}
	};

	/**
	 * A device of the test's own, or an invalid handle, with a message saying why the test is skipped: a warning when audio is
	 * disabled, info when the module can only share a device.
	 * Non-realtime, so nothing renders behind the test's back.
	 */
	FAudioDeviceHandle RequestUniqueDevice(FAutomationTestBase& Test)
	{
		FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
		if (!DeviceManager)
		{
			Test.AddWarning(TEXT("Audio is disabled in this process; skipping."));
			return FAudioDeviceHandle();
		}

		// A module that can't create more than one device answers a Unique request with any device it can share, the main
		// one or another, and this test shouldn't touch that device.
		IAudioDeviceModule* AudioDeviceModule = DeviceManager->GetAudioDeviceModule();
		if (!AudioDeviceModule || !AudioDeviceModule->IsAudioDeviceClassMulticlient())
		{
			Test.AddInfo(TEXT("The default audio module can't create a separate device; skipping."));
			return FAudioDeviceHandle();
		}

		FAudioDeviceParams Params;
		Params.Scope = EAudioDeviceScope::Unique;
		Params.RenderMode = Audio::EDeviceRenderMode::NonRealtime;
		FAudioDeviceHandle Device = DeviceManager->RequestAudioDevice(Params);
		if (!Test.TestTrue(TEXT("Created a non-realtime audio device"), Device.IsValid()))
		{
			return FAudioDeviceHandle();
		}

		return Device;
	}

	/** Records every completion delivered for the id into the state, which unregisters the id when it goes. */
	void RegisterRecorder(FTestState& State, const uint64 AudioComponentID)
	{
		State.RegisteredIds.AddUnique(AudioComponentID);
		Audio::RegisterOnActiveSoundComplete(AudioComponentID, Audio::FOnActiveSoundComplete::CreateLambda(
			[&State](const uint64 InAudioComponentID, const bool bInFailedToStart)
			{
				State.Completions.Add({ InAudioComponentID, bInFailedToStart });
			}));
	}

	/** A cue with no nodes, which the device refuses to start. */
	USoundBase* MakeUnplayableSound()
	{
		return NewObject<USoundCue>(GetTransientPackage());
	}

	/** A procedural wave of no fixed length, which the device starts and keeps until it is stopped. */
	USoundBase* MakePlayableSound()
	{
		USoundWaveProcedural* Wave = NewObject<USoundWaveProcedural>(GetTransientPackage());
		Wave->SetSampleRate(48000);
		Wave->NumChannels = 1;
		Wave->Duration = INDEFINITELY_LOOPING_DURATION;
		Wave->SoundGroup = SOUNDGROUP_Default;
		return Wave;
	}

	/** Starts Sound on Device under the id, with no UAudioComponent behind it, as a non-spatialized UI sound. */
	void StartComponentlessSound(FAudioDevice& Device, const uint64 AudioComponentID, USoundBase* Sound)
	{
		const TSharedRef<FActiveSound> ActiveSound = MakeShared<FActiveSound>();
		ActiveSound->SetComponentlessAudioComponentID(AudioComponentID, TEXT("ActiveSoundCompletionTest"));
		ActiveSound->SetSound(Sound);
		ActiveSound->bIsUISound = true;
		Device.AddNewActiveSound(ActiveSound, TArray<FAudioParameter>());
	}

	/** A component on the given device that plays Sound when asked. */
	UAudioComponent* MakeComponent(const FAudioDeviceHandle& Device, USoundBase* Sound)
	{
		UAudioComponent* Component = NewObject<UAudioComponent>(GetTransientPackage());
		Component->AudioDeviceID = Device.GetDeviceID();
		Component->bAutoDestroy = false;
		Component->SetSound(Sound);
		return Component;
	}
} // namespace ActiveSoundCompletionTest

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionComponentlessIdsTest,
	"Audio.Engine.ActiveSound.Completion.ComponentlessIds",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionComponentlessIdsTest::RunTest(const FString& Parameters)
{
	const uint64 First = FActiveSound::CreateComponentlessAudioComponentID();
	const uint64 Second = FActiveSound::CreateComponentlessAudioComponentID();

	TestTrue(TEXT("An id is never zero"), First != 0 && Second != 0);
	TestTrue(TEXT("Each id is new"), Second > First);
	TestNull(TEXT("No component is registered under the first id"), UAudioComponent::GetAudioComponentFromID(First));
	TestNull(TEXT("No component is registered under the second id"), UAudioComponent::GetAudioComponentFromID(Second));

	// A component constructed afterwards takes the next value of the same counter, so it can't land on either.
	UAudioComponent* Component = NewObject<UAudioComponent>(GetTransientPackage());
	TestTrue(TEXT("A component's id follows the componentless ones"), Component->GetAudioComponentID() > Second);
	Component->MarkAsGarbage();

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionFailedStartTest,
	"Audio.Engine.ActiveSound.Completion.FailedStart",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionFailedStartTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	// Also runs the commands the device sends to the audio thread inline, and the completions it sends back with them.
	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	FTestState State;
	const uint64 AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
	RegisterRecorder(State, AudioComponentID);

	StartComponentlessSound(*Device, AudioComponentID, MakeUnplayableSound());

	if (TestEqual(TEXT("The refused start reports one completion"), State.Completions.Num(), 1))
	{
		TestEqual(TEXT("It is reported under the sound's id"), State.Completions[0].AudioComponentID, AudioComponentID);
		TestTrue(TEXT("It is reported as a failed start"), State.Completions[0].bFailedToStart);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionStopTest,
	"Audio.Engine.ActiveSound.Completion.Stop",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionStopTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	FTestState State;
	const uint64 AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
	RegisterRecorder(State, AudioComponentID);

	StartComponentlessSound(*Device, AudioComponentID, MakePlayableSound());
	TestEqual(TEXT("A sound the device accepted reports nothing on its own"), State.Completions.Num(), 0);

	// The stop is only queued; the device's next update ends the sound, which is when it reports.
	Device->StopActiveSound(AudioComponentID);
	for (int32 UpdateIndex = 0; UpdateIndex < 8 && State.Completions.IsEmpty(); ++UpdateIndex)
	{
		Device->Update(true);
	}

	if (TestEqual(TEXT("The stopped sound reports one completion"), State.Completions.Num(), 1))
	{
		TestEqual(TEXT("It is reported under the sound's id"), State.Completions[0].AudioComponentID, AudioComponentID);
		TestFalse(TEXT("A stopped sound did not fail to start"), State.Completions[0].bFailedToStart);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionStopDuringShutdownTest,
	"Audio.Engine.ActiveSound.Completion.StopDuringShutdown",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionStopDuringShutdownTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	// With the guard off, the second stop below shuts the sound down twice and the third one leaves the device holding the
	// deleted sound, which can crash; there is nothing safe to check in that state.
	const IConsoleVariable* GuardCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.ActiveSound.GuardStopDuringShutdown"));
	if (!GuardCVar || GuardCVar->GetInt() == 0)
	{
		AddInfo(TEXT("au.ActiveSound.GuardStopDuringShutdown is off; skipping."));
		return true;
	}

	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	FTestState State;
	const uint64 AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
	RegisterRecorder(State, AudioComponentID);

	StartComponentlessSound(*Device, AudioComponentID, MakePlayableSound());

	FActiveSound* const* FoundSound = Device->GetActiveSounds().FindByPredicate([AudioComponentID](const FActiveSound* ActiveSound)
	{
		return ActiveSound->GetAudioComponentID() == AudioComponentID;
	});
	if (!TestNotNull(TEXT("The device holds the started sound"), FoundSound))
	{
		return true;
	}
	FActiveSound* ActiveSound = *FoundSound;

	// While an async occlusion trace is pending, the device can't delete a stopped sound, so it parks it on its pending delete
	// list until the flag clears. The sound stays valid all that time, and code holding it (an IActiveSoundUpdateInterface
	// subsystem, for one) may stop it again.
	ActiveSound->bAsyncOcclusionPending = true;
	Device->StopActiveSound(AudioComponentID);
	for (int32 UpdateIndex = 0; UpdateIndex < 8 && State.Completions.IsEmpty(); ++UpdateIndex)
	{
		Device->Update(true);
	}
	if (!TestEqual(TEXT("The stop ends the sound once"), State.Completions.Num(), 1)
		|| !TestTrue(TEXT("The stopped sound waits to be deleted"), Device->IsPendingStop(ActiveSound)))
	{
		// Don't touch the sound, which may be gone. Releasing the device force-deletes anything it still holds.
		return true;
	}

	// A second stop while it waits must not shut it down again, which would report a second completion.
	ActiveSound->Stop();
	Device->Update(true);
	if (!TestEqual(TEXT("Stopping a sound that is waiting to be deleted reports nothing more"), State.Completions.Num(), 1)
		|| !TestTrue(TEXT("The sound still waits to be deleted"), Device->IsPendingStop(ActiveSound)))
	{
		// As above: the sound may be gone, or queued to stop again, which the next update would act on after deleting it.
		return true;
	}

	// A stop in the same update that deletes it must not keep it from being deleted, or leave the device holding it. Only the
	// pointer's value is used from here on. (A stop issued while the device deletes the sound, from a subsystem's
	// NotifyActiveSoundDeleting, isn't covered here: it needs a subsystem registered on the device.)
	ActiveSound->Stop();
	ActiveSound->bAsyncOcclusionPending = false;
	Device->Update(true);
	TestFalse(TEXT("The device no longer holds the deleted sound"), Device->IsPendingStop(ActiveSound));
	TestEqual(TEXT("Deleting the sound reports nothing more"), State.Completions.Num(), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionUnregisterTest,
	"Audio.Engine.ActiveSound.Completion.Unregister",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionUnregisterTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	// An id whose delegate was dropped hears nothing.
	{
		FTestState State;
		const uint64 AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
		RegisterRecorder(State, AudioComponentID);
		Audio::UnregisterOnActiveSoundComplete(AudioComponentID);

		StartComponentlessSound(*Device, AudioComponentID, MakeUnplayableSound());
		TestEqual(TEXT("An unregistered id reports nothing"), State.Completions.Num(), 0);
	}

	// A delegate may unregister the id it is called for, from inside the call.
	{
		const uint64 AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
		int32 NumCalls = 0;
		Audio::RegisterOnActiveSoundComplete(AudioComponentID, Audio::FOnActiveSoundComplete::CreateLambda(
			[&NumCalls](const uint64 InAudioComponentID, bool)
			{
				++NumCalls;
				Audio::UnregisterOnActiveSoundComplete(InAudioComponentID);
			}));
		ON_SCOPE_EXIT
		{
			Audio::UnregisterOnActiveSoundComplete(AudioComponentID);
		};

		StartComponentlessSound(*Device, AudioComponentID, MakeUnplayableSound());
		StartComponentlessSound(*Device, AudioComponentID, MakeUnplayableSound());
		TestEqual(TEXT("A delegate that unregisters itself hears only the first completion"), NumCalls, 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionStatefulDelegateTest,
	"Audio.Engine.ActiveSound.Completion.StatefulDelegate",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionStatefulDelegateTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	// Each call records how many times this one delegate instance has been called, which only counts up if every
	// delivery runs the registered instance rather than a copy of it.
	const uint64 AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
	TArray<int32> CallCounts;
	Audio::RegisterOnActiveSoundComplete(AudioComponentID, Audio::FOnActiveSoundComplete::CreateLambda(
		[&CallCounts, NumCalls = 0](uint64, bool) mutable
		{
			CallCounts.Add(++NumCalls);
		}));
	ON_SCOPE_EXIT
	{
		Audio::UnregisterOnActiveSoundComplete(AudioComponentID);
	};

	StartComponentlessSound(*Device, AudioComponentID, MakeUnplayableSound());
	StartComponentlessSound(*Device, AudioComponentID, MakeUnplayableSound());

	if (TestEqual(TEXT("Both completions are delivered"), CallCounts.Num(), 2))
	{
		TestEqual(TEXT("The first call sees one call"), CallCounts[0], 1);
		TestEqual(TEXT("The second call sees the state the first left"), CallCounts[1], 2);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionComponentTest,
	"Audio.Engine.ActiveSound.Completion.Component",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionComponentTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	UAudioComponent* Component = MakeComponent(Device, MakeUnplayableSound());
	ON_SCOPE_EXIT
	{
		Component->MarkAsGarbage();
	};

	// A delegate registered under a component's own id hears the completion after the component does.
	FTestState State;
	bool bComponentStoppedFirst = false;
	State.RegisteredIds.Add(Component->GetAudioComponentID());
	Audio::RegisterOnActiveSoundComplete(Component->GetAudioComponentID(), Audio::FOnActiveSoundComplete::CreateLambda(
		[&State, &bComponentStoppedFirst, Component](const uint64 InAudioComponentID, const bool bInFailedToStart)
		{
			bComponentStoppedFirst = !Component->IsPlaying();
			State.Completions.Add({ InAudioComponentID, bInFailedToStart });
		}));

	// The component counts the play before handing it to the device, and only its completion takes the count back down.
	Component->Play();

	TestFalse(TEXT("The component heard its refused start and is no longer playing"), Component->IsPlaying());
	if (TestEqual(TEXT("The delegate heard the same completion"), State.Completions.Num(), 1))
	{
		TestTrue(TEXT("It is reported as a failed start"), State.Completions[0].bFailedToStart);
		TestTrue(TEXT("The component heard it before the delegate"), bComponentStoppedFirst);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActiveSoundCompletionLateRegistrationTest,
	"Audio.Engine.ActiveSound.Completion.LateRegistration",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FActiveSoundCompletionLateRegistrationTest::RunTest(const FString& Parameters)
{
	using namespace ActiveSoundCompletionTest;

	FAudioThreadSuspendContext AudioThreadSuspend;

	FAudioDeviceHandle Device = RequestUniqueDevice(*this);
	if (!Device.IsValid())
	{
		return true;
	}

	UAudioComponent* Component = MakeComponent(Device, MakeUnplayableSound());
	ON_SCOPE_EXIT
	{
		Component->OnAudioPlayStateChangedNative.Clear();
		Component->MarkAsGarbage();
	};

	// The component's own callback registers a delegate for its id while hearing the completion. That completion was
	// reported before the delegate existed, so the delegate doesn't hear it; the next one it does.
	FTestState State;
	const uint64 AudioComponentID = Component->GetAudioComponentID();
	Component->OnAudioPlayStateChangedNative.AddLambda([&State, AudioComponentID](const UAudioComponent*, EAudioComponentPlayState)
	{
		if (!State.RegisteredIds.Contains(AudioComponentID))
		{
			RegisterRecorder(State, AudioComponentID);
		}
	});

	Component->Play();
	TestTrue(TEXT("The component's callback registered the delegate"), State.RegisteredIds.Contains(AudioComponentID));
	TestEqual(TEXT("A delegate registered while its id's completion was being delivered doesn't hear that completion"), State.Completions.Num(), 0);

	Component->Play();
	TestEqual(TEXT("The next completion under the id reaches the delegate"), State.Completions.Num(), 1);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
