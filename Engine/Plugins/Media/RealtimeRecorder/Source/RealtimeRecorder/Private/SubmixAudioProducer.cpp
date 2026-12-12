// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "ISubmixBufferListener.h"
#include "RealtimeRecorderLog.h"
#include "RecorderAudioProducer.h"
#include "Sound/SoundSubmix.h"
#include "UObject/StrongObjectPtr.h"

#include <atomic>

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		/** A submix listener that stamps each buffer on the FPlatformTime clock. Called on the audio render thread. */
		class FRecorderSubmixListener : public ISubmixBufferListener
		{
		public:
			explicit FRecorderSubmixListener(const TWeakPtr<IAudioReceiver, ESPMode::ThreadSafe>& InReceiver)
				: Receiver(InReceiver)
				, Name(FString::Printf(TEXT("RealtimeRecorder_%p"), this))
			{
			}

			void RequestStop()
			{
				bStopped.store(true);
			}

			virtual void OnNewSubmixBuffer(const USoundSubmix* OwningSubmix, float* AudioData, int32 NumSamples, int32 NumChannels, const int32 SampleRate, double AudioClock) override
			{
				if (bStopped.load())
				{
					return;
				}
				TSharedPtr<IAudioReceiver, ESPMode::ThreadSafe> PinnedReceiver = Receiver.Pin();
				if (!PinnedReceiver.IsValid() || NumChannels <= 0 || SampleRate <= 0)
				{
					return;
				}
				// The device's sample clock is smooth where callback times jitter; it is anchored to the wall clock and
				// re-anchored after a hitch or clock reset. Buffered bursts can legitimately run ahead of wall time.
				const double Now = FPlatformTime::Seconds();
				double FirstSampleSeconds = AnchorWallSeconds + (AudioClock - AnchorAudioClock);
				if (!bAnchored || Now - FirstSampleSeconds > 0.040 || AudioClock < AnchorAudioClock)
				{
					AnchorWallSeconds = Now;
					AnchorAudioClock = AudioClock;
					FirstSampleSeconds = Now;
					bAnchored = true;
				}
				PinnedReceiver->OnAudio(AudioData, NumSamples / NumChannels, NumChannels, SampleRate, FirstSampleSeconds);
			}

			virtual const FString& GetListenerName() const override
			{
				return Name;
			}

		private:
			TWeakPtr<IAudioReceiver, ESPMode::ThreadSafe> Receiver;
			FString Name;
			std::atomic<bool> bStopped{ false };
			bool bAnchored = false;
			double AnchorWallSeconds = 0.0;
			double AnchorAudioClock = 0.0;
		};

		class FSubmixAudioProducer : public IAudioProducer
		{
		public:
			FSubmixAudioProducer(UWorld* InWorld, USoundSubmix* InSubmix)
				: World(InWorld)
				, Submix(InSubmix)
				, bHasExplicitSubmix(InSubmix != nullptr)
			{
			}

			virtual bool Start(const TSharedRef<IAudioReceiver, ESPMode::ThreadSafe>& Receiver, FString& OutError) override
			{
				if (Listener.IsValid())
				{
					OutError = TEXT("this submix audio producer is already started");
					return false;
				}
				FAudioDevice* const Device = FindDevice();
				if (Device == nullptr)
				{
					// No audio device (-nosound, a server): the recording warns and gets a silent track from the pipeline.
					OutError = FString::Printf(TEXT("there is no audio device for %s"), World.IsValid() ? *World->GetName() : TEXT("the engine"));
					return false;
				}
				if (bHasExplicitSubmix && !Submix.IsValid())
				{
					OutError = TEXT("the requested submix is no longer valid");
					return false;
				}
				if (bHasExplicitSubmix && Submix->IsDynamic(true))
				{
					UE_LOGF(LogRealtimeRecorder, Warning, "Recording a dynamic submix requires it to remain connected throughout capture");
				}
				DeviceId = Device->DeviceID;
				Listener = MakeShared<FRecorderSubmixListener, ESPMode::ThreadSafe>(Receiver);
				USoundSubmix& Target = Submix.IsValid() ? *Submix.Get() : Device->GetMainSubmixObject();
				RegisteredSubmix = TStrongObjectPtr<USoundSubmix>(&Target);
				Device->RegisterSubmixBufferListener(Listener.ToSharedRef(), Target);
				return true;
			}

			virtual void Stop() override
			{
				if (Listener.IsValid())
				{
					Listener->RequestStop();
				}
				if (Listener.IsValid() && RegisteredSubmix.IsValid())
				{
					if (FAudioDeviceManager* const Manager = FAudioDeviceManager::Get())
					{
						if (FAudioDevice* const Device = Manager->GetAudioDeviceRaw(DeviceId))
						{
							Device->UnregisterSubmixBufferListener(Listener.ToSharedRef(), *RegisteredSubmix.Get());
						}
					}
				}
				// The submix keeps only a weak reference, so releasing ours ends the callbacks even if the device is gone.
				Listener.Reset();
				RegisteredSubmix.Reset();
			}

			virtual FString GetDescription() const override
			{
				return Submix.IsValid() ? FString::Printf(TEXT("submix %s"), *Submix->GetName()) : FString(TEXT("the main submix"));
			}

		private:
			FAudioDevice* FindDevice() const
			{
				if (UWorld* const TargetWorld = World.Get())
				{
					if (FAudioDevice* const Device = TargetWorld->GetAudioDeviceRaw())
					{
						return Device;
					}
				}
				FAudioDeviceManager* const Manager = FAudioDeviceManager::Get();
				return Manager ? Manager->GetMainAudioDeviceRaw() : nullptr;
			}

			TWeakObjectPtr<UWorld> World;
			TWeakObjectPtr<USoundSubmix> Submix;
			bool bHasExplicitSubmix = false;
			TSharedPtr<FRecorderSubmixListener, ESPMode::ThreadSafe> Listener;
			TStrongObjectPtr<USoundSubmix> RegisteredSubmix;
			Audio::FDeviceId DeviceId = 0;
		};
	}

	TSharedRef<IAudioProducer, ESPMode::ThreadSafe> MakeSubmixAudioProducer(UWorld* World, USoundSubmix* Submix)
	{
		return MakeShared<Private::FSubmixAudioProducer, ESPMode::ThreadSafe>(World, Submix);
	}
}
