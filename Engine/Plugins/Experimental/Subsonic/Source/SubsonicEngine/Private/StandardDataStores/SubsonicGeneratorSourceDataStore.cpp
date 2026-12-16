// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StandardDataStores/SubsonicGeneratorSourceDataStore.h"

#include "Algo/AnyOf.h"
#include "Algo/Transform.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioMixerDevice.h"
#include "AudioParameter.h"
#include "AudioThread.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "IAudioMixerGeneratorSource.h"
#include "IAudioParameterTransmitter.h"
#include "MetasoundSource.h"
#include "Misc/App.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Sound/SoundBase.h"
#include "Sound/SoundWave.h"
#include "StandardDataStores/SubsonicRelay.h"
#include "StandardDataStores/SubsonicStandardDataStoreHandles.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicAudioParameterConversion.h"
#include "SubsonicCoreLog.h"
#include "SubsonicGenerator.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicMemory.h"
#include "SubsonicSubsystem.h"
#include "SubsonicWaveGenerator.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SubsonicGeneratorSourceDataStore)

#include <atomic>


namespace UE::Subsonic
{
	namespace GeneratorSourceDataStorePrivate
	{
		// Monotonic counter feeding FSoundGeneratorInitParams::InstanceID and
		// FParameterTransmitterInitParams::InstanceID. The MetaSound DataChannel router pairs
		// generator (reader) and transmitter (writer) by (AudioDeviceID, InstanceID), so each
		// Subsonic generator MUST have a unique InstanceID; sharing causes parameter cross-talk.
		// Starts at 1 so 0 stays unused (matches the FSoundGeneratorInitParams default sentinel).
		static std::atomic<uint64> NextInstanceID { 1 };

		// Splits ParameterStore into isolated generator parameters (for the render-thread relay)
		// and an FAudioParameter array (for the FAudioThread transmitter dispatch). These should
		// ideally follow the same path through the relay, but this requires a refactor from the
		// transmitter system. A built-in name goes to the transmitter if Sound consumes a float input
		// of that name (see GetConsumedFloatInputNames), since the graph then takes the value rather
		// than the DSP. The asset tells this before the MetaSound's graph is built, so a value sent
		// before then reaches the graph once it renders, as the transmitter holds it until then.
		static void SplitTransmitterParameters(const FGeneratorSourceParameterStore& ParameterStore, USoundBase* Sound, FGeneratorSourceParameterStore& OutBuiltInParams, TArray<FAudioParameter>& OutInputs)
		{
			const FInstancedPropertyBag& Bag = ParameterStore.GetConstParameters();
			const UPropertyBag* BagStruct = Bag.GetPropertyBagStruct();
			if (!BagStruct)
			{
				return;
			}

			// Bag descriptors carry sanitized names; ParameterInfo is keyed identically
			// (sanitized) and carries the associated Sound asset parameter name on
			// FSourceParameterInfo::ParameterName, so the recovery is a direct lookup.
			const TMap<FName, FSourceParameterInfo>& ParamInfo = ParameterStore.GetParameterInfo();

			// Only a built-in needs to know which names Sound consumes, so a store of Sound's own inputs asks nothing.
			const bool bHasBuiltIn = Algo::AnyOf(BagStruct->GetPropertyDescs(), [&ParamInfo](const FPropertyBagPropertyDesc& Desc)
			{
				const FSourceParameterInfo* Info = ParamInfo.Find(Desc.Name);
				return FSubsonicGenerator::IsBuiltInParameter(Info ? Info->ParameterName : Desc.Name);
			});
			const TSet<FName> ConsumedNames = bHasBuiltIn ? GetConsumedFloatInputNames(Sound) : TSet<FName>();

			TArray<FPropertyBagPropertyDesc> BuiltInDescs;
			for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
			{
				const FSourceParameterInfo* Info = ParamInfo.Find(Desc.Name);
				const FName OriginalName = Info ? Info->ParameterName : Desc.Name;

				if (FSubsonicGenerator::IsBuiltInParameter(OriginalName) && !ConsumedNames.Contains(OriginalName))
				{
					BuiltInDescs.Add(Desc);
					continue;
				}

				FAudioParameter Param;
				if (BagEntryToAudioParameter(Bag, Desc, OriginalName, Param))
				{
					OutInputs.Add(MoveTemp(Param));
				}
			}

			if (!BuiltInDescs.IsEmpty())
			{
				OutBuiltInParams.Parameters.AddProperties(BuiltInDescs);
				OutBuiltInParams.Parameters.CopyMatchingValuesByName(Bag);
			}
		}

		// Result of CreateMetaSoundGenerator or CreateWaveGenerator: the generator + (for MetaSounds)
		// the paired transmitter, plus the InstanceID that wired the two together via the Router.
		struct FCreatedGenerator
		{
			TSharedPtr<FSubsonicGenerator> Generator;
			TSharedPtr<Audio::IParameterTransmitter> Transmitter;
			uint64 InstanceID = 0;
		};

#if WITH_EDITOR
		bool IsEditorPreviewDevice(Audio::FDeviceId DeviceId)
		{
			if (const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get())
			{
				for (const UWorld* World : DeviceManager->GetWorldsUsingAudioDevice(DeviceId))
				{
					if (World && World->WorldType == EWorldType::EditorPreview)
					{
						return true;
					}
				}
			}

			return false;
		}
#endif // WITH_EDITOR

		// Creates an FSubsonicGenerator on the MetaSound path, plus a parameter transmitter paired
		// with it through a new InstanceID.
		FCreatedGenerator CreateMetaSoundGenerator(UMetaSoundSource& MetaSound, Audio::FMixerDevice& AudioDevice)
		{
			FCreatedGenerator Result;
			Result.InstanceID = NextInstanceID.fetch_add(1, std::memory_order_relaxed);

			const float SampleRate = AudioDevice.GetSampleRate();

			// Ensure the MetaSound graph is registered and compiled.
			MetaSound.InitResources();

			FSoundGeneratorInitParams InitParams;
			InitParams.AudioDeviceID = AudioDevice.DeviceID;
			InitParams.SampleRate = SampleRate;
			InitParams.AudioMixerNumOutputFrames = AudioDevice.GetNumOutputFrames();
			InitParams.NumChannels = MetaSound.NumChannels;
			InitParams.NumFramesPerCallback = AudioDevice.GetNumOutputFrames();
			InitParams.AudioComponentId = 0;
			InitParams.InstanceID = Result.InstanceID;

#if WITH_EDITOR
			InitParams.bIsPreviewSound = IsEditorPreviewDevice(AudioDevice.DeviceID);
#endif // WITH_EDITOR

			TArray<FAudioParameter> DefaultParams;
			MetaSound.InitParameters(DefaultParams, NAME_None);
			ISoundGeneratorPtr MSGenPtr = MetaSound.CreateSoundGenerator(InitParams, MoveTemp(DefaultParams));
			if (!MSGenPtr.IsValid())
			{
				return FCreatedGenerator{ };
			}

			// Pair a parameter transmitter on the same DataChannel via matching InstanceID.
			// DefaultParams was moved into CreateSoundGenerator; the transmitter doesn't
			// need them again - they're already living on the generator side.
			Audio::FParameterTransmitterInitParams TransmitterParams;
			TransmitterParams.InstanceID = Result.InstanceID;
			TransmitterParams.SampleRate = SampleRate;
			TransmitterParams.AudioDeviceID = AudioDevice.DeviceID;
			Result.Transmitter = MetaSound.CreateParameterTransmitter(MoveTemp(TransmitterParams));

			Result.Generator = MakeShared<FSubsonicGenerator>(MSGenPtr, SampleRate);
			return Result;
		}

		// Creates an FSubsonicGenerator on the wave path, which loops the wave when bLoop is set.
		// A wave has no transmitter, so it takes no InstanceID.
		FCreatedGenerator CreateWaveGenerator(USoundWave& Sound, Audio::FMixerDevice& AudioDevice, bool bLoop)
		{
			// Skip the wave path in non-audio contexts. USoundWave::GetSoundWaveProxy()
			// returns a default-initialized proxy when !FApp::CanEverRenderAudio(), and
			// while the deref is technically safe (TSharedRef is non-null), the data
			// behind it is empty and not useful for playback. Mirror the gate applied
			// elsewhere in this CL for the codec path.
			if (!FApp::CanEverRenderAudio())
			{
				return FCreatedGenerator{ };
			}

			const TSharedRef<const FSoundWaveProxy> Proxy = Sound.GetSoundWaveProxy();
			TSharedRef<FWaveGenerator> WaveGen = MakeShared<FWaveGenerator>(Proxy->GetSoundWaveDataRef(), &AudioDevice);
			return FCreatedGenerator{ .Generator = MakeShared<FSubsonicGenerator>(WaveGen, AudioDevice.GetSampleRate(), bLoop) };
		}

		// Returns true if the instance is fully empty and can be removed from the store.
		bool ClearStaleSoundsOnInstance(FInstanceSources& Instances)
		{
			Instances.ReleasedSources.RemoveAll([](const FReleasedSource& Released)
			{
				return !Released.Source || Released.Source->IsDone();
			});

			if (Instances.ActiveSource != nullptr && Instances.ActiveSource->IsDone())
			{
				Instances.ActiveSource.Reset();
				Instances.Generator.Reset();
				Instances.Transmitter.Reset();
			}

			return Instances.ActiveSource == nullptr && Instances.ReleasedSources.IsEmpty();
		}

		// Whether the addressable source plays to an end of its own, which Max Count counts. One the next play stops is left
		// out, since that play stops it, as is one that is done.
		bool IsActiveSourceCounted(const FInstanceSources& Instances)
		{
			return Instances.ActiveSource && !Instances.ActiveSource->IsDone() && !Instances.bActiveSourceStoppedByNextPlay;
		}

		// Whether a released source plays to an end of its own, which Max Count counts. One already stopped is left out, as
		// is one that is done.
		bool IsReleasedSourceCounted(const FReleasedSource& Released)
		{
			return Released.Source && !Released.bStopped && !Released.Source->IsDone();
		}

		// The sounds of Instances that play to an end of their own, addressable or released.
		int32 CountPlayingSounds(const FInstanceSources& Instances)
		{
			int32 NumPlaying = IsActiveSourceCounted(Instances) ? 1 : 0;
			for (const FReleasedSource& Released : Instances.ReleasedSources)
			{
				NumPlaying += IsReleasedSourceCounted(Released) ? 1 : 0;
			}
			return NumPlaying;
		}

		// Stops the Count oldest of the sounds CountPlayingSounds counts: released ones in the order they started, then the
		// addressable one, which started last. The addressable one is only marked, so the play that releases it next stops
		// it. Only Steal reaches it, to make room for its own sound: Limit stops no more than the sounds past Max Count, which
		// is at least one, so the newest always stays.
		void StopOldestSounds(FInstanceSources& Instances, FSubsonicRelay& Relay, int32 Count)
		{
			for (FReleasedSource& Released : Instances.ReleasedSources)
			{
				if (Count <= 0)
				{
					return;
				}

				if (IsReleasedSourceCounted(Released) && Released.Generator)
				{
					Relay.EnqueueCommand(FRelayCommand(Released.Generator, FRelayCommand::FStop()));
					Released.bStopped = true;
					--Count;
				}
			}

			if (Count > 0 && IsActiveSourceCounted(Instances))
			{
				Instances.bActiveSourceStoppedByNextPlay = true;
			}
		}

		// Whether the sound started: false when Limit refuses it at Trigger's MaxCount, or when no device, generator or free
		// mixer generator source can play it.
		bool PlaySoundOnInstance(
			USubsonicGeneratorSourceDataStore& DataStore,
			FName Name,
			USoundWave& Sound,
			FInstanceSources& InstanceSources,
			FSubsonicRelay& Relay,
			const FGeneratorSourceParameterStore& Params,
			const FGeneratorSourceTrigger& Trigger,
			const FSoundContainerEntryPlaybackData* StackedValues,
			const FSoundContainerPlay* ContainerPlay)
		{
			// Sounds that finished since the last tick do not count.
			ClearStaleSoundsOnInstance(InstanceSources);
			const int32 NumPlaying = CountPlayingSounds(InstanceSources);
			if (!Trigger.CanPlay(NumPlaying))
			{
				// Limit first brings the name within its Max Count, stopping the oldest of the sounds a play under a looser
				// policy left, so no sound plays past the policy the name plays under now.
				StopOldestSounds(InstanceSources, Relay, NumPlaying - Trigger.MaxCount);
				UE_LOGF(LogSubsonic, Warning,
					"Ignoring play of '%ls' on GeneratorSource '%ls': "
						"%d of its sounds are playing, which is its Max Count.",
					*Sound.GetName(), *Name.ToString(), FMath::Min(NumPlaying, Trigger.MaxCount))
				return false;
			}

			if (FAudioDeviceManager* AudioDeviceManager = FAudioDeviceManager::Get())
			{
				if (Audio::FMixerDevice* AudioDevice = DataStore.GetMutableMixerDevice())
				{
					UMetaSoundSource* MetaSound = Cast<UMetaSoundSource>(&Sound);
					FCreatedGenerator Created = MetaSound
						? CreateMetaSoundGenerator(*MetaSound, *AudioDevice)
						: CreateWaveGenerator(Sound, *AudioDevice, Trigger.bLoop);
					if (!Created.Generator.IsValid())
					{
						return false;
					}

					// Before any command reaches the generator, so its first parameters already stack with them.
					if (StackedValues)
					{
						Created.Generator->SetStackedValues(*StackedValues);
					}

					TSharedPtr<Audio::IAudioMixerGeneratorSource> NewSource = TSharedPtr<Audio::IAudioMixerGeneratorSource>(AudioDevice->CreateGeneratorSource(Created.Generator.ToSharedRef()).Release());

					// A source the mixer could not allocate, as when every generator source is busy, is done before it plays
					// and would play nothing, so the name keeps the sound it has.
					if (NewSource.IsValid() && NewSource->IsDone())
					{
						UE_LOGF(LogSubsonic, Warning,
							"Ignoring play of '%ls' on GeneratorSource '%ls': the mixer has no free generator source.",
							*Sound.GetName(), *Name.ToString())
						return false;
					}

					if (NewSource.IsValid())
					{
						// Only now that the new sound is sure to start, so a start the mixer refuses stops nothing.
						StopOldestSounds(InstanceSources, Relay, Trigger.CountToSteal(NumPlaying));

						if (InstanceSources.ActiveSource != nullptr)
						{
							// The next play stops a looping wave, a MetaSound that plays until stopped, and one a Steal
							// picked.
							const bool bStop = InstanceSources.bActiveSourceStoppedByNextPlay;
							if (bStop)
							{
								Relay.EnqueueCommand(FRelayCommand(InstanceSources.Generator, FRelayCommand::FStop()));
							}

							FReleasedSource Released;
							Released.Source = MoveTemp(InstanceSources.ActiveSource);
							Released.Generator = InstanceSources.Generator;
							Released.bStopped = bStop;
							Released.Sound = InstanceSources.Sound;
							Released.ContainerPlay = MoveTemp(InstanceSources.ContainerPlay);
							InstanceSources.ReleasedSources.Add(MoveTemp(Released));
						}

						InstanceSources.Generator = MoveTemp(Created.Generator);
						InstanceSources.Transmitter = MoveTemp(Created.Transmitter);
						InstanceSources.InstanceID = Created.InstanceID;
						InstanceSources.Sound = &Sound;
						InstanceSources.ContainerPlay = ContainerPlay ? TOptional<FSoundContainerPlay>(*ContainerPlay) : TOptional<FSoundContainerPlay>();
						InstanceSources.bActiveSourceStoppedByNextPlay = Trigger.bStoppedByNextPlay;
						InstanceSources.ParameterStore = { };
						Params.MergeInto(InstanceSources.ParameterStore);
						InstanceSources.ApplyParameters(Relay);

						InstanceSources.Generator->SetSource(NewSource.ToWeakPtr());
						Relay.EnqueueCommand(FRelayCommand(InstanceSources.Generator, FRelayCommand::FPlay()));

						InstanceSources.ActiveSource = MoveTemp(NewSource);
						return true;
					}
				}
			}

			return false;
		}

		void StopSoundOnInstance(FInstanceSources& Instances, FSubsonicRelay& Relay, TOptional<float> ReleaseTime)
		{
			if (Instances.ActiveSource != nullptr)
			{
				FReleasedSource Released;
				Released.Source = MoveTemp(Instances.ActiveSource);
				Released.Generator = Instances.Generator;
				Released.bStopped = true;
				Released.Sound = Instances.Sound;
				Released.ContainerPlay = MoveTemp(Instances.ContainerPlay);
				Instances.ReleasedSources.Add(MoveTemp(Released));

				Relay.EnqueueCommand(FRelayCommand(Instances.Generator, FRelayCommand::FStop{ .ReleaseTime = ReleaseTime }));

				Instances.Generator.Reset();
				Instances.Transmitter.Reset();
			}
		}

		void StopAllOnInstance(FInstanceSources& Instances, FSubsonicRelay& Relay)
		{
			if (Instances.Generator)
			{
				Relay.EnqueueCommand(FRelayCommand(Instances.Generator, FRelayCommand::FStop()));
			}

			for (FReleasedSource& Released : Instances.ReleasedSources)
			{
				if (Released.Generator)
				{
					Relay.EnqueueCommand(FRelayCommand(Released.Generator, FRelayCommand::FStop()));
				}
			}

			Instances.ActiveSource.Reset();
			Instances.Generator.Reset();
			Instances.Transmitter.Reset();
			Instances.ReleasedSources.Empty();
		}
	} // namespace GeneratorSourceDataStorePrivate

	void FInstanceSources::ApplyParameters(FSubsonicRelay& Relay)
	{
		ApplyParameters(Relay, ParameterStore);
	}

	void FInstanceSources::ApplyParameters(FSubsonicRelay& Relay, const FGeneratorSourceParameterStore& Params)
	{
		using namespace GeneratorSourceDataStorePrivate;

		if (!Generator)
		{
			return;
		}

		USoundBase* SoundPtr = Sound.Get();
		FGeneratorSourceParameterStore SourceParams;
		TArray<FAudioParameter> TransmitterParams;
		SplitTransmitterParameters(Params, SoundPtr, SourceParams, TransmitterParams);

		// Source Params -> render thread via the existing relay command queue.
		if (!SourceParams.IsEmpty())
		{
			Relay.EnqueueCommand(FRelayCommand(Generator, FRelayCommand::FSetParameters{ .Payload = MakeShared<FGeneratorSourceParameterStore>(MoveTemp(SourceParams)) }));
		}

		// Convert UObject pointers to ProxyData and deliver them through the Sound's parameter transmitter.
		if (Transmitter.IsValid() && !TransmitterParams.IsEmpty() && SoundPtr)
		{
			SoundPtr->InitParameters(TransmitterParams, FName("Subsonic"));

			TWeakPtr<Audio::IParameterTransmitter> TransmitterWeak = Transmitter;
			FAudioThread::RunCommandOnAudioThread([TransmitterWeak, Params = MoveTemp(TransmitterParams)]() mutable
			{
				if (TSharedPtr<Audio::IParameterTransmitter> Pinned = TransmitterWeak.Pin())
				{
					Pinned->SetParameters(MoveTemp(Params));
				}
			});
		}
	}

	USubsonicGeneratorSourceDataStore::USubsonicGeneratorSourceDataStore()
		: FTickableGameObject(ETickableTickType::Never)
		, Relay(MakeShared<FSubsonicRelay>())
	{
	}

	void USubsonicGeneratorSourceDataStore::Initialize(FSubsystemCollectionBase& Collection)
	{
		Super::Initialize(Collection);
		SetTickableTickType(ETickableTickType::Always);
		PreDeviceDestroyedHandle = FAudioDeviceManagerDelegates::OnPreAudioDeviceDestroyed.AddUObject(this, &USubsonicGeneratorSourceDataStore::OnPreAudioDeviceDestroyed);
	}

	void USubsonicGeneratorSourceDataStore::Deinitialize()
	{
		SetTickableTickType(ETickableTickType::Never);

		FAudioDeviceManagerDelegates::OnPreAudioDeviceDestroyed.Remove(PreDeviceDestroyedHandle);
		PreDeviceDestroyedHandle.Reset();

		StopAllSounds();

		Super::Deinitialize();
	}

	void USubsonicGeneratorSourceDataStore::OnPreAudioDeviceDestroyed(Audio::FDeviceId InDeviceId)
	{
		if (InDeviceId == GetAudioDeviceId())
		{
			StopAllSounds();
		}
	}

	void USubsonicGeneratorSourceDataStore::StopAllSounds()
	{
		auto StopAll = [this](FName, FInstanceSources& Instances)
		{
			GeneratorSourceDataStorePrivate::StopAllOnInstance(Instances, *Relay);
		};
		Sources.Empty(StopAll);
	}

	const UScriptStruct* USubsonicGeneratorSourceDataStore::GetAudioHandleType() const
	{
		return FGeneratorSourceHandle::StaticStruct();
	}

	void USubsonicGeneratorSourceDataStore::OnCollectionRegistered(const FCollectionHandle& InHandle)
	{
	}

	void USubsonicGeneratorSourceDataStore::OnExecutorRegistered(const Core::FSubsonicExecutor& InExecutor)
	{
	}

	void USubsonicGeneratorSourceDataStore::OnExecutorUnregistered(const Core::FSubsonicExecutor& InExecutor)
	{
		const FExecutorScopeKey Key(InExecutor);
		Sources.ForEach(Key, [this](FName, FInstanceSources& Instances)
		{
			GeneratorSourceDataStorePrivate::StopAllOnInstance(Instances, *Relay);
		});
		Sources.Remove(Key);
	}

	USoundWave* USubsonicGeneratorSourceDataStore::FindPlayableSound(UObject& Asset)
	{
		if (UMetaSoundSource* MetaSound = Cast<UMetaSoundSource>(&Asset))
		{
			return MetaSound;
		}
		return Asset.GetClass() == USoundWave::StaticClass() ? CastChecked<USoundWave>(&Asset) : nullptr;
	}

	bool USubsonicGeneratorSourceDataStore::PlaySound(const FExecutorScopeKey& InKey, FName Name, USoundWave& Sound, const FGeneratorSourceParameterStore& Params, const FGeneratorSourceTrigger& Trigger,
		const FSoundContainerEntryPlaybackData* StackedValues, const FSoundContainerPlay* ContainerPlay)
	{
		FInstanceSources& Instances = Sources.FindOrAdd(InKey, Name);
		return GeneratorSourceDataStorePrivate::PlaySoundOnInstance(*this, Name, Sound, Instances, *Relay, Params, Trigger, StackedValues, ContainerPlay);
	}

	const FSoundContainerPlay* USubsonicGeneratorSourceDataStore::FindContainerPlay(const FExecutorScopeKey& InKey, FName Name) const
	{
		const FInstanceSources* Instances = Sources.Find(InKey, Name);
		return Instances && Instances->ActiveSource ? Instances->ContainerPlay.GetPtrOrNull() : nullptr;
	}

	void USubsonicGeneratorSourceDataStore::UpdatePlayedSounds(const FExecutorScopeKey& InKey, FName Name, const void* ActionId,
		TFunctionRef<void(FSoundContainerPlay& Play, const USoundBase& Sound, bool bIsAddressable, FGeneratorSourceSoundUpdate& OutUpdate)> MakeUpdate)
	{
		FInstanceSources* Instances = ActionId ? Sources.Find(InKey, Name) : nullptr;
		if (!Instances)
		{
			return;
		}

		// Levels go to the generator as they are, with no parameter store to build or split.
		const auto SendLevels = [this](const TSharedPtr<FSubsonicGenerator>& Generator, const SoundContainer::FGeneratorLevels& Levels)
		{
			Relay->EnqueueCommand(FRelayCommand(Generator, FRelayCommand::FSetLevels{ .Levels = Levels }));
		};

		const USoundBase* ActiveSound = Instances->Sound.Get();
		if (Instances->ActiveSource && Instances->Generator && ActiveSound && Instances->ContainerPlay && Instances->ContainerPlay->ActionId == ActionId)
		{
			FGeneratorSourceSoundUpdate Update;
			MakeUpdate(Instances->ContainerPlay.GetValue(), *ActiveSound, /*bIsAddressable*/ true, Update);
			if (Update.Levels.IsSet())
			{
				SendLevels(Instances->Generator, Update.Levels.GetValue());
			}
			if (!Update.Inputs.IsEmpty())
			{
				Instances->ApplyParameters(*Relay, Update.Inputs);
			}
		}

		// A released sound takes the levels its generator applies; a MetaSound's inputs need the transmitter, which only the
		// addressable sound keeps.
		for (FReleasedSource& Released : Instances->ReleasedSources)
		{
			const USoundBase* ReleasedSound = Released.Sound.Get();
			if (!Released.Generator || !ReleasedSound || !Released.ContainerPlay || Released.ContainerPlay->ActionId != ActionId)
			{
				continue;
			}

			FGeneratorSourceSoundUpdate Update;
			MakeUpdate(Released.ContainerPlay.GetValue(), *ReleasedSound, /*bIsAddressable*/ false, Update);
			if (Update.Levels.IsSet())
			{
				SendLevels(Released.Generator, Update.Levels.GetValue());
			}
		}
	}

	void USubsonicGeneratorSourceDataStore::StopSound(const FExecutorScopeKey& InKey, FName Name, TOptional<float> ReleaseTime)
	{
		if (FInstanceSources* Instances = Sources.Find(InKey, Name))
		{
			GeneratorSourceDataStorePrivate::StopSoundOnInstance(*Instances, *Relay, ReleaseTime);
		}
	}

	void USubsonicGeneratorSourceDataStore::SetParameters(const FExecutorScopeKey& InKey, FName SourceName, FGeneratorSourceParameterStore Params)
	{
		if (FInstanceSources* Instances = Sources.Find(InKey, SourceName))
		{
			Instances->ParameterStore = MoveTemp(Params);
			Instances->ApplyParameters(*Relay);
		}
	}

	void USubsonicGeneratorSourceDataStore::StopOldestSounds(const FExecutorScopeKey& InKey, const FName Name, const int32 Count)
	{
		if (FInstanceSources* Instances = Count > 0 ? Sources.Find(InKey, Name) : nullptr)
		{
			GeneratorSourceDataStorePrivate::StopOldestSounds(*Instances, *Relay, Count);
		}
	}

	int32 USubsonicGeneratorSourceDataStore::ReleaseFinishedAndCountPlaying(const FExecutorScopeKey& InKey, FName Name)
	{
		FInstanceSources* Instances = Sources.Find(InKey, Name);
		if (!Instances)
		{
			return 0;
		}

		// As a play does before it counts, so a refusal leaves no finished sound's mixer source allocated until the tick.
		GeneratorSourceDataStorePrivate::ClearStaleSoundsOnInstance(*Instances);
		return GeneratorSourceDataStorePrivate::CountPlayingSounds(*Instances);
	}

	const USoundBase* USubsonicGeneratorSourceDataStore::FindPlayingSound(const FExecutorScopeKey& InKey, FName Name) const
	{
		const FInstanceSources* Instances = Sources.Find(InKey, Name);
		return Instances && Instances->ActiveSource.IsValid() ? Instances->Sound.Get() : nullptr;
	}

	void USubsonicGeneratorSourceDataStore::Tick(float DeltaTime)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(USubsonicGeneratorSourceDataStore::Tick);
		LLM_SCOPE_BYTAG(Audio_Subsonic);

		// In editor, the device handle can briefly go invalid during
		// live coding session, so wait to report until a valid mixer
		// device is rebound or the data store is reinitialized.
		if (!GetAudioDeviceHandle().IsValid())
		{
			return;
		}

		if (Audio::FMixerDevice* MixerDevice = GetMutableMixerDevice())
		{
			Relay->Tick(*MixerDevice);
		}

		// Clear stale sounds.
		TArray<TPair<FExecutorScopeKey, FName>> ToRemove;
		Sources.ForEach([&ToRemove](const FExecutorScopeKey& Key, const FName& Name, FInstanceSources& Instances)
		{
			if (GeneratorSourceDataStorePrivate::ClearStaleSoundsOnInstance(Instances))
			{
				ToRemove.Emplace(Key, Name);
			}
		});

		for (const TPair<FExecutorScopeKey, FName>& Entry : ToRemove)
		{
			Sources.Remove(Entry.Key, Entry.Value);
		}
	}

	TStatId USubsonicGeneratorSourceDataStore::GetStatId() const
	{
		RETURN_QUICK_DECLARE_CYCLE_STAT(USubsonicGeneratorSourceDataStore, STATGROUP_Tickables);
	}
}
