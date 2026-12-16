// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AudioDevice.h"
#include "AudioDeviceHandle.h"
#include "AudioDeviceManager.h"
#include "AudioMixerDevice.h"
#include "Engine/Engine.h"
#include "MediaIOCoreAudioOutput.h"
#include "MediaIOCoreSubsystem.h"
#include "Misc/FrameRate.h"
#include "Subsystems/EngineSubsystem.h"
#include "Subsystems/SubsystemCollection.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

/**
 * Initialize subscribes the subsystem to audio device destruction and Deinitialize removes that subscription,
 * so a deinitialized subsystem is no longer called when an audio device goes away.
 * Uses its own subsystem object, the engine's subsystem instance is not touched.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOSubsystemDeinitializeUnsubscribesTest, "Plugins.MediaIO.Subsystem.DeinitializeStopsDeviceDestroyedNotifications",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOSubsystemDeinitializeUnsubscribesTest::RunTest(const FString& Parameters)
{
	UMediaIOCoreSubsystem* Subsystem = NewObject<UMediaIOCoreSubsystem>(GetTransientPackage());
	if (!Subsystem)
	{
		AddError(TEXT("The test setup failed: no subsystem object"));
		return false;
	}

	FAudioDeviceManagerDelegates::FOnAudioDeviceDestroyed& DeviceDestroyed = FAudioDeviceManagerDelegates::OnAudioDeviceDestroyed;
	TestFalse(TEXT("A new subsystem does not listen for audio device destruction before Initialize"), DeviceDestroyed.IsBoundToObject(Subsystem));

	{
		FSubsystemCollection<UEngineSubsystem> Collection;
		Subsystem->Initialize(Collection);
		TestTrue(TEXT("Initialize subscribes the subsystem to audio device destruction"), DeviceDestroyed.IsBoundToObject(Subsystem));

		Subsystem->Deinitialize();
		TestFalse(TEXT("Deinitialize removes the subsystem from audio device destruction"), DeviceDestroyed.IsBoundToObject(Subsystem));
	}

	// Safety net: never leave a binding to this object behind, even when an assert above failed.
	DeviceDestroyed.RemoveAll(Subsystem);
	Subsystem->MarkAsGarbage();
	return true;
}

/**
 * Without an audio device handle, CreateAudioOutput falls back to the main audio device capture and returns an output
 * that carries the requested channel count, frame rate, latency and sample rate. The number of input channels the
 * subsystem reports is 0 before any capture exists and matches the output's input channel count after.
 * The sample rate and channel count follow the main audio device when there is one (0 when audio is disabled).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOSubsystemMainDeviceAudioOutputTest, "Plugins.MediaIO.Subsystem.AudioOutputWithoutDeviceUsesMainCapture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOSubsystemMainDeviceAudioOutputTest::RunTest(const FString& Parameters)
{
	// The main capture takes the engine's device rate and channel count, so the request must match them.
	uint32 EngineSampleRate = 0;
	int32 EngineChannels = 0;
	if (GEngine)
	{
		const FAudioDeviceHandle MainDevice = GEngine->GetMainAudioDevice();
		if (MainDevice.IsValid())
		{
			EngineSampleRate = static_cast<uint32>(MainDevice->GetSampleRate());
			EngineChannels = static_cast<const Audio::FMixerDevice*>(MainDevice.GetAudioDevice())->GetDeviceOutputChannels();
		}
	}

	UMediaIOCoreSubsystem* Subsystem = NewObject<UMediaIOCoreSubsystem>(GetTransientPackage());
	if (!Subsystem)
	{
		AddError(TEXT("The test setup failed: no subsystem object"));
		return false;
	}

	TestEqual(TEXT("Input channel count is 0 before any audio output was created"), Subsystem->GetNumAudioInputChannels(), 0);

	UMediaIOCoreSubsystem::FCreateAudioOutputArgs Args;
	Args.NumOutputChannels = static_cast<uint32>(FMath::Max(EngineChannels, 6));
	Args.TargetFrameRate = FFrameRate(30000, 1001);
	Args.MaxSampleLatency = 4096;
	Args.OutputSampleRate = EngineSampleRate;
	// Args.AudioDeviceHandle stays invalid: this selects the main device capture.

	const TSharedPtr<FMediaIOAudioOutput> Output = Subsystem->CreateAudioOutput(Args);
	if (TestTrue(TEXT("An audio output is created without an audio device handle"), Output.IsValid()))
	{
		TestEqual(TEXT("Output channel count is the requested one"), Output->NumOutputChannels, static_cast<int32>(Args.NumOutputChannels));
		TestTrue(TEXT("Output frame rate is the requested one"), Output->TargetFrameRate == Args.TargetFrameRate);
		TestEqual(TEXT("Output sample latency is the requested one"), static_cast<int64>(Output->MaxSampleLatency), static_cast<int64>(Args.MaxSampleLatency));
		TestEqual(TEXT("Output sample rate is the requested one"), static_cast<int64>(Output->OutputSampleRate), static_cast<int64>(Args.OutputSampleRate));
		TestEqual(TEXT("Output input channel count is the engine device channel count"), Output->NumInputChannels, EngineChannels);
		TestEqual(TEXT("Subsystem input channel count matches the main capture behind the output"), Subsystem->GetNumAudioInputChannels(), Output->NumInputChannels);
	}

	Subsystem->MarkAsGarbage();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
