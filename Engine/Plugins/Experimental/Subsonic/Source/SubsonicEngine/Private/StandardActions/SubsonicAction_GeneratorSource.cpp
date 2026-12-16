// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StandardActions/SubsonicAction_GeneratorSource.h"

#include "Algo/AnyOf.h"
#include "Containers/Set.h"
#include "IAudioMixerGeneratorSource.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "Math/UnrealMathUtility.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentVersioning.h"
#include "MetasoundGlobals.h"
#include "MetasoundSource.h"
#include "Misc/Optional.h"
#include "Misc/StringBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "StandardDataStores/SubsonicGeneratorSourceDataStore.h"
#include "StandardDataStores/SubsonicSoundContainerDataStore.h"
#include "SubsonicBuiltInParameters.h"
#include "SubsonicCoreLog.h"
#include "SubsonicDeviceUtils.h"
#include "SubsonicExecutor.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicHandles.h"
#include "SubsonicParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicValidation.h"
#include "UObject/SoftObjectPath.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetData.h"
#include "MetasoundFrontendQuery.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "UObject/UObjectGlobals.h"
#endif // WITH_EDITOR

namespace UE::Subsonic
{
	namespace GeneratorSourceActionPrivate
	{
		// Warns once for each source name and wave, as every play can pick the same wave a binding supplies.
		void WarnUnplayablePick(FName SourceName, int32 EntryIndex, const FSoftObjectPath& WavePath)
		{
			static TSet<FString> Warned;
			bool bIsWarned = false;
			Warned.Add(FString::Printf(TEXT("%s|%s"), *SourceName.ToString(), *WavePath.ToString()), &bIsWarned);
			if (!bIsWarned)
			{
				UE_LOGF(LogSubsonic, Warning, "Play Source '%ls': the sound of entry %d, '%ls', fails to load or is not an exact SoundWave, which a container holds only, so the play picks another entry.",
					*SourceName.ToString(), EntryIndex, *WavePath.ToString());
			}
		}

		// Warns once for each source name and MetaSound that the MetaSound plays nothing: a MetaSound Patch, which a
		// Generator Source cannot play yet, as it plays only a MetaSound Source's generator.
		void WarnUnplayableMetaSound(FName SourceName, const UObject& MetaSound)
		{
			static TSet<FString> Warned;
			bool bIsWarned = false;
			Warned.Add(FString::Printf(TEXT("%s|%s"), *SourceName.ToString(), *MetaSound.GetPathName()), &bIsWarned);
			if (!bIsWarned)
			{
				UE_LOGF(LogSubsonic, Warning, "Play Source '%ls': '%ls' is a %ls, which a Generator Source cannot play yet, so the play plays nothing.",
					*SourceName.ToString(), *MetaSound.GetPathName(), *MetaSound.GetClass()->GetName());
			}
		}

		// The MetaSound Kind holds, or the one a binding on it supplies, which an object parameter whose class implements the
		// MetaSound document interface can drive.
		UObject* ResolveMetaSound(const FSubsonicEventAction_GeneratorSourcePlay& Action, const FGeneratorSourcePlaySound_MetaSound& Kind, const Core::FExecutorContext& InContext)
		{
			static const FName MetaSoundPath = FSubsonicEventAction_GeneratorSourcePlay::MakeMetaSoundPropertyPath();
			TScriptInterface<IMetaSoundDocumentInterface> MetaSound = Kind.MetaSound;
			const FName BoundParamName = Action.GetBoundParameterForProperty(MetaSoundPath);
			if (!BoundParamName.IsNone())
			{
				const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(&Action, InContext.ActionScriptStruct, MetaSoundPath);
				if (Resolved.Property)
				{
					Core::BindingUtils::CopyBoundParameter(InContext, BoundParamName, *Resolved.Property, &MetaSound);
				}
			}
			return MetaSound.GetObject();
		}

		// Action-relative binding path of the instanced struct that holds Play Source's kind, "Context.Sound".
		FName MakeSoundKindPath()
		{
			static const FName Path = Core::BindingUtils::MakePathName(
			{
				GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Context),
				GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound)
			});
			return Path;
		}

		// Action-relative binding path of the store of a MetaSound's inputs, "Context.SourceParameters".
		FName MakeSourceParametersPath()
		{
			static const FName Path = Core::BindingUtils::MakePathName(
			{
				GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Context),
				GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, SourceParameters)
			});
			return Path;
		}


#if WITH_EDITOR
		// The one sound a play plays if it is loaded, without loading it, for a check made every frame: the MetaSound kind's
		// MetaSound Source, or Single mode's wave.
		const USoundWave* GetResidentSound(const FGeneratorSourcePlayContext& Context)
		{
			if (Context.Sound.GetPtr<FGeneratorSourcePlaySound_MetaSound>())
			{
				return Cast<UMetaSoundSource>(Context.FindMetaSound());
			}

			const FSoundContainer* Sounds = Context.FindSounds();
			return Sounds && Sounds->IsMode<FSoundContainerMode_Single>() && !Sounds->SoundData.IsEmpty() ? Sounds->SoundData[0].SoundWave.Get() : nullptr;
		}

		// Play Source's live push (see FSoundContainerConsumer::PushAuditionValues): the set the action plays its sound with,
		// the built-in values for a selector's waves or a plain wave, the store otherwise. A sound's own values, its window,
		// fades and release or a MetaSound's inputs, reach it only while the source still plays the sound they are set for.
		// A selector's waves each play their own, which a push would write over, as their stop and decay are live, and a
		// sound that started under another setup, such as a selector's wave before a switch to Single mode or a sound since
		// replaced, keeps its own until the event plays again. The shared values reach whatever plays, and the generator
		// stacks a selector wave's own level, pitch and filters on them.
		void PushAuditionValues(const Core::FSubsonicExecutor& Executor, const Core::FSubsonicEventActionBase& ActionBase)
		{
			const FSubsonicEventAction_GeneratorSourcePlay& PlayAction = static_cast<const FSubsonicEventAction_GeneratorSourcePlay&>(ActionBase);
			const FName SourceName = PlayAction.GetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle));
			if (SourceName.IsNone())
			{
				return;
			}

			const Core::FExecutorScopeKey ScopeKey(Executor);
			USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
			if (!DataStore)
			{
				return;
			}

			const FSoundContainer* Sounds = PlayAction.Context.FindSounds();
			const bool bIsSelector = PlayAction.Context.IsSoundMode<FSoundContainerMode_Selector>();
			const USoundWave* Sound = bIsSelector ? nullptr : PlayAction.Context.GetSound();
			const bool bPlaysSound = Sound && DataStore->FindPlayingSound(ScopeKey, SourceName) == Sound;
			FGeneratorSourceParameterStore SourceParameters;
			if (Sounds && (bIsSelector || Sound))
			{
				// The source keeps the random amounts its play picked, so an edit moves its values without a new pick.
				const FSoundContainerPlaybackData* Shared = Sounds->ContainerData.GetPtr<FSoundContainerPlaybackData>();
				const FSoundContainerEntryPlaybackData* Entry = bPlaysSound ? Sounds->GetEntryData<FSoundContainerEntryPlaybackData>(0) : nullptr;
				const FSoundContainerPlay* Play = DataStore->FindContainerPlay(ScopeKey, SourceName);
				const FSoundContainerPlaybackData PlayedShared = UE::SoundContainer::ApplyRandomDeltas(Shared ? *Shared : FSoundContainerPlaybackData(), Play ? Play->SharedDeltas : FSoundContainerRandomDeltas());
				SourceParameters = SoundContainer::MakeBuiltInParameterStore(PlayedShared, Entry ? *Entry : FSoundContainerEntryPlaybackData());
				if (!bPlaysSound)
				{
					const FName EntryParameterNames[] =
					{
						BuiltInParameters::StartTime,
						BuiltInParameters::StopTime,
						BuiltInParameters::AttackTime,
						BuiltInParameters::DecayTime,
						BuiltInParameters::ReleaseTime
					};
					SourceParameters.GetParameters().RemovePropertiesByName(EntryParameterNames);
				}
			}
			else if (bPlaysSound)
			{
				SourceParameters = PlayAction.Context.SourceParameters;
			}
			else
			{
				// A MetaSound's inputs fit only the MetaSound they are set for.
				return;
			}

			DataStore->SetParameters(ScopeKey, SourceName, MoveTemp(SourceParameters));
		}

		// Whether a picker offers Asset for the MetaSound kind (see FGeneratorSourcePlayContext::CanTakeMetaSound): from its
		// asset registry tags while they are up to date, so a picker loads nothing, and from the loaded document otherwise.
		bool IsMetaSoundAsset(const FAssetData& Asset)
		{
			// From the class path alone: FAssetData::IsInstanceOf also needs the asset's path.
			const UClass* AssetClass = Asset.AssetClassPath.IsValid() ? FindObject<UClass>(Asset.AssetClassPath) : nullptr;
			if (!AssetClass || !AssetClass->ImplementsInterface(UMetaSoundDocumentInterface::StaticClass()))
			{
				return false;
			}

			// If the MetaSound is loaded, then the class info reads its document's version, so this first waits for the async
			// task that versions a loaded MetaSound, which can write that version while it is read.
			if (const UObject* Resident = Asset.FastGetAsset(false))
			{
				Metasound::Frontend::FVersioningManager::Get().WaitUntilSingleVersioningTaskComplete(*Resident);
			}

			const Metasound::Frontend::FMetaSoundClassInfo ClassInfo(Asset);
			if (ClassInfo.bIsValid)
			{
				return FGeneratorSourcePlayContext::HasSourceInterfaces([&ClassInfo](FName InterfaceName)
				{
					return ClassInfo.InheritsInterface(InterfaceName);
				});
			}

			const UObject* Loaded = Asset.GetAsset();
			return Loaded && FGeneratorSourcePlayContext::CanTakeMetaSound(*Loaded);
		}

		// Reports a MetaSound kind that plays nothing: one with no MetaSound, one that does not declare the UE.Source
		// interface and an output format, and a MetaSound Patch, which a Generator Source cannot play yet. A binding on the
		// MetaSound can supply one validation cannot see, which the play judges (see Execute).
		void ValidateMetaSound(const FSubsonicEventAction_GeneratorSourcePlay& Action, const FGeneratorSourcePlaySound_MetaSound& Kind, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext)
		{
			if (!Action.GetBoundParameterForProperty(FSubsonicEventAction_GeneratorSourcePlay::MakeMetaSoundPropertyPath()).IsNone())
			{
				return;
			}

			UObject* MetaSound = Kind.MetaSound.GetObject();
			if (!MetaSound)
			{
				OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
				{
					.Severity = Core::Validation::ESeverity::Warning,
					.Message = NSLOCTEXT("SubsonicEngine", "GeneratorSourcePlay_NoMetaSound", "Play Source has no MetaSound set, so it plays nothing."),
					.ProducerId = "ActionConfig"
				});
			}
			else if (!FGeneratorSourcePlayContext::CanTakeMetaSound(*MetaSound))
			{
				OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
				{
					.Severity = Core::Validation::ESeverity::Error,
					.Message = FText::Format(NSLOCTEXT("SubsonicEngine", "GeneratorSourcePlay_MetaSoundNotSource",
						"The MetaSound '{0}' does not declare the UE.Source interface and an output format, which Play Source needs; it will not produce audio."),
						FText::FromString(MetaSound->GetPathName())),
					.ProducerId = "ActionConfig"
				});
			}
			else if (!USubsonicGeneratorSourceDataStore::FindPlayableSound(*MetaSound))
			{
				OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
				{
					.Severity = Core::Validation::ESeverity::Warning,
					.Message = FText::Format(NSLOCTEXT("SubsonicEngine", "GeneratorSourcePlay_PatchNotPlayable",
						"'{0}' is a MetaSound Patch, which Play Source cannot play yet, since it builds a generator from a MetaSound Source only; it will not produce audio."),
						FText::FromString(MetaSound->GetPathName())),
					.ProducerId = "ActionConfig"
				});
			}
		}
#endif // WITH_EDITOR
	} // namespace GeneratorSourceActionPrivate

	FGeneratorSourceTrigger FGeneratorSourceTrigger::Make(const USoundWave& Sound, const ESubsonicTriggerMode TriggerMode, const ESoundContainerPlaybackMode PlaybackMode, const int32 MaxCount)
	{
		// A MetaSound plays as its graph does, so the playback mode is not its to follow. The next play stops one that plays
		// until stopped, with no limit.
		if (Sound.IsA<UMetaSoundSource>())
		{
			if (!Sound.IsOneShot())
			{
				return FGeneratorSourceTrigger{ .bStoppedByNextPlay = true };
			}

			return FGeneratorSourceTrigger{ .bSteal = TriggerMode == ESubsonicTriggerMode::Steal, .MaxCount = FMath::Max(1, MaxCount) };
		}

		return MakeForPlainWave(TriggerMode, PlaybackMode, MaxCount);
	}

	FGeneratorSourceTrigger FGeneratorSourceTrigger::MakeForPlainWave(const ESubsonicTriggerMode TriggerMode, const ESoundContainerPlaybackMode PlaybackMode, const int32 MaxCount)
	{
		// A loop never ends, so the next play stops it, with no limit.
		if (PlaybackMode == ESoundContainerPlaybackMode::Loop)
		{
			return FGeneratorSourceTrigger{ .bLoop = true, .bStoppedByNextPlay = true };
		}

		return FGeneratorSourceTrigger{ .bSteal = TriggerMode == ESubsonicTriggerMode::Steal, .MaxCount = FMath::Max(1, MaxCount) };
	}

	bool FGeneratorSourceTrigger::CanPlay(const int32 NumPlaying) const
	{
		return MaxCount <= 0 || bSteal || NumPlaying < MaxCount;
	}

	int32 FGeneratorSourceTrigger::CountToSteal(const int32 NumPlaying) const
	{
		return bSteal && MaxCount > 0 ? FMath::Max(0, NumPlaying - MaxCount + 1) : 0;
	}

	FGeneratorSourcePlayContext::FGeneratorSourcePlayContext()
	{
		Sound.InitializeAs<FGeneratorSourcePlaySound_SoundContainer>();
		ConformSoundsToMode();
	}

	const FSoundContainerRules& FGeneratorSourcePlayContext::GetSoundRules()
	{
		static const FSoundContainerRules Rules
		{
			.ContainerDataType = FSoundContainerPlaybackData::StaticStruct(),
			.EntryDataType = FSoundContainerEntryPlaybackData::StaticStruct()
		};
		return Rules;
	}

	bool FGeneratorSourcePlayContext::CanTakeMetaSound(const UObject& Asset)
	{
		const IMetaSoundDocumentInterface* Document = Cast<IMetaSoundDocumentInterface>(&Asset);
		if (!Document)
		{
			return false;
		}

#if WITH_EDITORONLY_DATA
		// If the MetaSound still versions on the async task its load starts in the editor, then this waits for that task,
		// since it can change the interfaces read below while they are read. It doesn't wait on the MetaSound's references,
		// which a full versioning wait walks on every call, since the card checks its sound every frame.
		Metasound::Frontend::FVersioningManager::Get().WaitUntilSingleVersioningTaskComplete(Asset);
#endif // WITH_EDITORONLY_DATA

		const TSet<FMetasoundFrontendVersion>& Interfaces = Document->GetConstDocument().Interfaces;
		return HasSourceInterfaces([&Interfaces](FName InterfaceName)
		{
			return Algo::AnyOf(Interfaces, [InterfaceName](const FMetasoundFrontendVersion& Version) { return Version.Name == InterfaceName; });
		});
	}

	bool FGeneratorSourcePlayContext::HasSourceInterfaces(TFunctionRef<bool(FName InterfaceName)> HasInterface)
	{
		if (!HasInterface(Metasound::Frontend::SourceInterface::GetVersion().Name))
		{
			return false;
		}

		for (const Metasound::Engine::FOutputAudioFormatInfoPair& Format : Metasound::Engine::GetOutputAudioFormatInfo())
		{
			if (HasInterface(Format.Value.InterfaceVersion.Name))
			{
				return true;
			}
		}
		return false;
	}

	const FSoundContainer* FGeneratorSourcePlayContext::FindSounds() const
	{
		const FGeneratorSourcePlaySound_SoundContainer* ContainerKind = Sound.GetPtr<FGeneratorSourcePlaySound_SoundContainer>();
		return ContainerKind ? &ContainerKind->Container : nullptr;
	}

	FSoundContainer* FGeneratorSourcePlayContext::FindMutableSounds()
	{
		FGeneratorSourcePlaySound_SoundContainer* ContainerKind = Sound.GetMutablePtr<FGeneratorSourcePlaySound_SoundContainer>();
		return ContainerKind ? &ContainerKind->Container : nullptr;
	}

	UObject* FGeneratorSourcePlayContext::FindMetaSound() const
	{
		const FGeneratorSourcePlaySound_MetaSound* MetaSoundKind = Sound.GetPtr<FGeneratorSourcePlaySound_MetaSound>();
		return MetaSoundKind ? MetaSoundKind->MetaSound.GetObject() : nullptr;
	}

	FSoundContainer& FGeneratorSourcePlayContext::SwitchToSounds()
	{
		if (!FindSounds())
		{
			Sound.InitializeAs<FGeneratorSourcePlaySound_SoundContainer>();
			ConformSoundsToMode();
		}
		return *FindMutableSounds();
	}

	bool FGeneratorSourcePlayContext::SwitchToMetaSound(UObject* MetaSound)
	{
		if (MetaSound && !CanTakeMetaSound(*MetaSound))
		{
			return false;
		}

		if (!Sound.GetPtr<FGeneratorSourcePlaySound_MetaSound>())
		{
			Sound.InitializeAs<FGeneratorSourcePlaySound_MetaSound>();
		}
		Sound.GetMutable<FGeneratorSourcePlaySound_MetaSound>().MetaSound = TScriptInterface<IMetaSoundDocumentInterface>(MetaSound);
		return true;
	}

	void FGeneratorSourcePlayContext::ConformSoundsToMode()
	{
		if (FSoundContainer* Sounds = FindMutableSounds())
		{
			Sounds->Conform(GetSoundRules());
		}
	}

	USoundWave* FGeneratorSourcePlayContext::GetSound() const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FGeneratorSourcePlayContext::GetSound);

		if (UObject* MetaSound = FindMetaSound())
		{
			return USubsonicGeneratorSourceDataStore::FindPlayableSound(*MetaSound);
		}

		const FSoundContainer* Sounds = FindSounds();
		if (!Sounds || !Sounds->IsMode<FSoundContainerMode_Single>() || Sounds->SoundData.IsEmpty())
		{
			return nullptr;
		}
		return UE::SoundContainer::LoadEntryWave(Sounds->SoundData[0]);
	}

	int32 FGeneratorSourcePlayContext::PickSoundIndex(TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const
	{
		const FSoundContainer* Sounds = FindSounds();
		return Sounds ? Sounds->PickIndex(GetShuffleState) : INDEX_NONE;
	}

	void FGeneratorSourcePlayContext::SetSoundMode(TInstancedStruct<FSoundContainerMode> NewMode)
	{
		SwitchToSounds().SetMode(MoveTemp(NewMode), GetSoundRules());
	}

#if WITH_EDITOR
	TMap<FName, TArray<FAvailableSourceParameter>> FGeneratorSourcePlayContext::GetAvailableParameters() const
	{
		return SourceParameters.GetAvailableParameters(GetSound());
	}

	bool FGeneratorSourcePlayContext::RemoveStaleParameters()
	{
		// If a sound is set but GetSound returns none, as for a MetaSound Patch or a wave that fails to load, then every
		// parameter stays, since no sound lists the inputs they set.
		const USoundWave* PlayedSound = GetSound();
		const FSoundContainer* Sounds = FindSounds();
		const bool bIsWaveSet = Sounds && Sounds->IsMode<FSoundContainerMode_Single>() && !Sounds->SoundData.IsEmpty() && !Sounds->SoundData[0].SoundWave.IsNull();
		if (!PlayedSound && (FindMetaSound() || bIsWaveSet))
		{
			return false;
		}
		return SourceParameters.RemoveStaleParameters(PlayedSound);
	}

	void FGeneratorSourcePlayContext::RepopulateInterfaceParameterMetadata()
	{
		SourceParameters.RepopulateInterfaceParameterMetadata(GetSound());
	}

	bool FGeneratorSourcePlayContext::ResolveDefaultValue(FName ParamName, FAudioParameter& OutValue) const
	{
		return FGeneratorSourceParameterStore::ResolveDefaultValue(GetSound(), ParamName, OutValue);
	}
#endif // WITH_EDITOR

	void FSubsonicEventAction_GeneratorSourcePlay::Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSubsonicEventAction_GeneratorSourcePlay::Execute);

		using namespace UE::Subsonic::Core;
		using namespace GeneratorSourceActionPrivate;

		// With no handle the action addresses nothing: NAME_None would key one source that every such action shares.
		// Checked before the pick, which loads waves.
		static const FName HandlePath = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle);
		const FName HandleName = GetAudioHandleName(HandlePath);
		if (HandleName.IsNone())
		{
			return;
		}

		const FExecutorScopeKey ScopeKey(InExecutor);
		USubsonicGeneratorSourceDataStore* GeneratorSourceDataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
		USubsonicSoundContainerDataStore* SoundContainerDataStore = FindDeviceSubsystem<USubsonicSoundContainerDataStore>(ScopeKey);
		if (!GeneratorSourceDataStore || !SoundContainerDataStore)
		{
			return;
		}

		// The MetaSound kind plays its MetaSound, or the one a binding supplies, with the parameters set on it. Its graph
		// decides how long it plays, so the trigger reads no playback mode (see FGeneratorSourceTrigger::Make).
		if (const FGeneratorSourcePlaySound_MetaSound* MetaSoundKind = Context.Sound.GetPtr<FGeneratorSourcePlaySound_MetaSound>())
		{
			UObject* MetaSound = ResolveMetaSound(*this, *MetaSoundKind, InContext);
			USoundWave* Sound = MetaSound ? USubsonicGeneratorSourceDataStore::FindPlayableSound(*MetaSound) : nullptr;
			if (!Sound)
			{
				if (MetaSound)
				{
					WarnUnplayableMetaSound(HandleName, *MetaSound);
				}
				return;
			}

			FSoundContainerPlay ContainerPlay
			{
				.ActionId = this,
				.bPlaysInputs = true
			};
			const FGeneratorSourceParameterStore SourceParameters = ResolveParameter<FGeneratorSourceParameterStore>(InContext, MakeSourceParametersPath());
			const FGeneratorSourceTrigger Trigger = FGeneratorSourceTrigger::Make(*Sound, TriggerMode, ESoundContainerPlaybackMode::OneShot, MaxCount);

			// If the MetaSound starts, then the executor keeps it loaded, as it keeps a container's pick and Play Sound's
			// MetaSound, since the source holds it only weakly and nothing else may hold one a binding supplies.
			if (GeneratorSourceDataStore->PlaySound(ScopeKey, HandleName, *Sound, SourceParameters, Trigger, nullptr, &ContainerPlay))
			{
				SoundContainerDataStore->KeepWave(ScopeKey, *Sound);
			}
			return;
		}

		// With neither kind, as data that sets none can hold, nothing plays.
		if (!Context.FindSounds())
		{
			return;
		}

		// ResolveParameter overlays every binding nested in the container, on an entry's wave or one of its values or on a
		// shared value, onto a copy, converting a value of another width and an object into a soft reference. The pick
		// reads that copy, so a wave a binding supplies makes its entry eligible and one a binding clears takes it out.
		static const FName SoundsPath = MakeSoundsPropertyPath();
		FSoundContainer Sounds = ResolveParameter<FSoundContainer>(InContext, SoundsPath);

		// Picks advance a copy of the shuffle, stored only once a pick plays, so a pick set aside never counts as the entry
		// that played last, and the next pick still keeps clear of the one that did.
		TOptional<FSoundContainerShuffle> PickShuffle;
		const auto GetShuffleState = [SoundContainerDataStore, &ScopeKey, &InHandle, &PickShuffle]() -> FSoundContainerShuffle&
		{
			if (!PickShuffle.IsSet())
			{
				PickShuffle.Emplace(SoundContainerDataStore->FindOrAddShuffle(ScopeKey, InHandle));
			}
			return PickShuffle.GetValue();
		};

		// If no entry names a wave, then nothing plays and the name's sources play on, since the limit below would otherwise
		// stop the sources past Max Count for a play that cannot start. The pick loads nothing.
		int32 SoundIndex = Sounds.PickIndex(GetShuffleState);
		if (SoundIndex == INDEX_NONE)
		{
			return;
		}

		// Under Limit, a name that already has Max Count sounds playing refuses the pick, after stopping the sounds past it,
		// and finding that before the pick loads spares a load the play would waste. The container holds exact SoundWaves
		// only, so its playback mode decides the trigger before any wave loads. Steal refuses none. The count first frees
		// the mixer sources of the name's sounds that finished, as a play's does, so the plays after a refusal can have them.
		// The playback mode is the resolved container's, the one that picks.
		const FGeneratorSourceTrigger Trigger = FGeneratorSourceTrigger::MakeForPlainWave(TriggerMode, Sounds.PlaybackMode, MaxCount);
		const int32 NumPlaying = GeneratorSourceDataStore->ReleaseFinishedAndCountPlaying(ScopeKey, HandleName);
		if (!Trigger.CanPlay(NumPlaying))
		{
			// Limit first brings the name within its Max Count, as a play does.
			GeneratorSourceDataStore->StopOldestSounds(ScopeKey, HandleName, NumPlaying - Trigger.MaxCount);
			UE_LOGF(LogSubsonic, Warning, "Ignoring play on GeneratorSource '%ls': %d of its sounds are playing, which is its Max Count.",
				*HandleName.ToString(), FMath::Min(NumPlaying, Trigger.MaxCount));
			return;
		}

		// A binding can supply a wave that fails to load, or one of a class the container does not hold, which validation
		// cannot see. Its entry is set aside for this play, with a warning, and another picked, so a selector plays one of the
		// waves it can. Each pass sets an entry aside, so the loop ends.
		USoundWave* Sound = nullptr;
		while (SoundIndex != INDEX_NONE)
		{
			Sound = SoundContainerDataStore->LoadWave(ScopeKey, Sounds, SoundIndex);
			if (Sound)
			{
				break;
			}

			WarnUnplayablePick(HandleName, SoundIndex, Sounds.SoundData[SoundIndex].SoundWave.ToSoftObjectPath());
			Sounds.SoundData[SoundIndex].SoundWave.Reset();
			Sound = nullptr;
			PickShuffle.Reset();
			SoundIndex = Sounds.PickIndex(GetShuffleState);
		}

		if (!Sound)
		{
			return;
		}

		// The sound remembers what its play resolved, so a bound value that changes while it plays reaches it, and a value its
		// event passed stays as passed (see OnBoundValuesChanged).
		FSoundContainerPlay ContainerPlay
		{
			.ActionId = this,
			.EntryIndex = SoundIndex
		};
		// The container holds exact SoundWaves only, which LoadWave checks, so the pick plays with the container's values.
		// Each play picks its own shared and entry values within the offsets of those that randomize, and the sound keeps the
		// amounts picked for its level, pitch and filters.
		const FSoundContainerPlaybackData* Shared = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
		const FSoundContainerEntryPlaybackData* Entry = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(SoundIndex);
		ContainerPlay.Shared = Shared ? *Shared : FSoundContainerPlaybackData();
		ContainerPlay.Entry = Entry ? *Entry : FSoundContainerEntryPlaybackData();
		const FSoundContainerPlaybackData PlayedShared = UE::SoundContainer::RandomizeSharedValues(ContainerPlay.Shared, &ContainerPlay.SharedDeltas);
		const FSoundContainerEntryPlaybackData PlayedEntry = UE::SoundContainer::RandomizeEntryValues(ContainerPlay.Entry, Sound->Duration, Sounds.PlaybackMode, &ContainerPlay.EntryDeltas);
		const FGeneratorSourceParameterStore SourceParameters = SoundContainer::MakeBuiltInParameterStore(PlayedShared, PlayedEntry);

		// Only a selector's waves carry level, pitch and filters of their own; Single mode's one wave plays the shared ones. If
		// the entry holds no playback data, then it stacks the defaults, which change nothing, so values a binding supplies for
		// the entry later still reach the play, as they do for Play Sound.
		TOptional<FSoundContainerEntryPlaybackData> StackedValues;
		if (Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			StackedValues = PlayedEntry;
			ContainerPlay.bStacksEntryLevels = true;
		}

		// A pick that starts stays loaded with the executor and moves the shuffle on; one the source refuses, as when the
		// mixer has no free generator source, is neither kept nor counted as played.
		if (GeneratorSourceDataStore->PlaySound(ScopeKey, HandleName, *Sound, SourceParameters, Trigger, StackedValues.GetPtrOrNull(), &ContainerPlay))
		{
			SoundContainerDataStore->KeepWave(ScopeKey, *Sound);
			if (PickShuffle.IsSet())
			{
				SoundContainerDataStore->FindOrAddShuffle(ScopeKey, InHandle) = MoveTemp(PickShuffle.GetValue());
			}
		}
	}

	bool FSubsonicEventAction_GeneratorSourcePlay::ObservesBoundValue(const FName PropertyPath, uint32& OutKey) const
	{
		using FLiveValueKey = SoundContainer::FLiveValueKey;

		// Only a container's waves play its levels; a MetaSound plays its inputs.
		static const FName SoundsPath = MakeSoundsPropertyPath();
		FLiveValueKey Key;
		if (Context.FindSounds())
		{
			Key.Levels = SoundContainer::FindBoundLevels(SoundsPath, PropertyPath);
		}
		if (Key.Levels.Holder != SoundContainer::FBoundLevels::EHolder::None)
		{
			Key.Value = FLiveValueKey::EValue::Levels;
		}
		else if (SoundContainer::IsInParameterStore(GeneratorSourceActionPrivate::MakeSourceParametersPath(), PropertyPath))
		{
			Key.Value = FLiveValueKey::EValue::SourceParameters;
		}
		else
		{
			return false;
		}

		OutKey = Key.Pack();
		return true;
	}

	void FSubsonicEventAction_GeneratorSourcePlay::OnBoundValuesChanged(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& /*InHandle*/, const Core::FExecutorContext& InContext, TConstArrayView<Core::FObservedBindingChange> Changes) const
	{
		using namespace GeneratorSourceActionPrivate;
		using SoundContainer::ELevels;
		using FLiveValueKey = SoundContainer::FLiveValueKey;

		static const FName HandlePath = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle);
		const FName HandleName = GetAudioHandleName(HandlePath);
		const Core::FExecutorScopeKey ScopeKey(InExecutor);
		USubsonicGeneratorSourceDataStore* DataStore = HandleName.IsNone() ? nullptr : FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
		if (!DataStore)
		{
			return;
		}

		// What the changed bindings set, by the keys ObservesBoundValue gave them.
		static const FName SoundsPath = MakeSoundsPropertyPath();
		SoundContainer::FPlayLevelUpdater LevelUpdater(*this, SoundsPath, InContext, [this, &InContext]()
		{
			return ResolveParameter<FSoundContainer>(InContext, SoundsPath);
		});
		TArray<Core::FObservedBindingChange, TInlineAllocator<4>> InputChanges;
		for (const Core::FObservedBindingChange& Change : Changes)
		{
			const FLiveValueKey Key = FLiveValueKey::Unpack(Change.Key);
			if (Key.Value == FLiveValueKey::EValue::Levels)
			{
				LevelUpdater.Add(Change, Key.Levels);
			}
			else if (Key.Value == FLiveValueKey::EValue::SourceParameters)
			{
				InputChanges.Add(Change);
			}
		}

		if (LevelUpdater.IsEmpty() && InputChanges.IsEmpty())
		{
			return;
		}

		// Each read once, when the first sound needs it, and only if one does.
		TOptional<FGeneratorSourceParameterStore> SourceParameters;
		DataStore->UpdatePlayedSounds(ScopeKey, HandleName, this, [&](FSoundContainerPlay& Play, const USoundBase& Sound, const bool bIsAddressable, FGeneratorSourceSoundUpdate& OutUpdate)
		{
			// A MetaSound plays with the inputs set on it, as Execute starts it, which only the addressable sound can take. Only the inputs whose bindings changed are sent, so one an execution set from its event keeps that value.
			if (Play.bPlaysInputs)
			{
				if (bIsAddressable && !InputChanges.IsEmpty())
				{
					if (!SourceParameters.IsSet())
					{
						SourceParameters = ResolveParameter<FGeneratorSourceParameterStore>(InContext, MakeSourceParametersPath());
						SoundContainer::KeepChangedParameters(*this, SourceParameters.GetValue(), MakeSourceParametersPath(), InputChanges);
					}
					OutUpdate.Inputs = SourceParameters.GetValue();
				}
				return;
			}

			// A wave plays the container's levels, a selector wave's own stacked on them, moved by the random amounts its play
			// picked. Only the levels that moved are sent.
			if (!LevelUpdater.IsEmpty())
			{
				ELevels SharedMoved = ELevels::None;
				ELevels EntryMoved = ELevels::None;
				LevelUpdater.Update(Play, Sound, SharedMoved, EntryMoved);
				const SoundContainer::FGeneratorLevels Levels = SoundContainer::FGeneratorLevels::Make(Play, SharedMoved, EntryMoved);
				if (Levels.SharedLevels != ELevels::None || Levels.EntryLevels != ELevels::None)
				{
					OutUpdate.Levels = Levels;
				}
			}
		});
	}

	FName FSubsonicEventAction_GeneratorSourcePlay::MakeSoundsPropertyPath()
	{
		const FName Segments[] =
		{
			GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Context),
			GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound),
			GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlaySound_SoundContainer, Container)
		};
		return Core::BindingUtils::MakePathName(Segments);
	}

	FName FSubsonicEventAction_GeneratorSourcePlay::MakeMetaSoundPropertyPath()
	{
		const FName Segments[] =
		{
			GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Context),
			GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound),
			GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlaySound_MetaSound, MetaSound)
		};
		return Core::BindingUtils::MakePathName(Segments);
	}

	FName FSubsonicEventAction_GeneratorSourcePlay::MakeSoundEntryPropertyPath(int32 Index)
	{
		return SoundContainer::MakeEntryPropertyPath(MakeSoundsPropertyPath(), Index);
	}

	FName FSubsonicEventAction_GeneratorSourcePlay::MakeSoundPropertyPath(int32 Index)
	{
		return SoundContainer::MakeWavePropertyPath(MakeSoundsPropertyPath(), Index);
	}

	const FSoundContainerConsumer& FSubsonicEventAction_GeneratorSourcePlay::GetSoundContainerConsumer()
	{
		static const FSoundContainerConsumer Consumer
		{
			.ContainerPath = MakeSoundsPropertyPath(),
			.MetaSoundPath = MakeMetaSoundPropertyPath(),
			.Rules = &FGeneratorSourcePlayContext::GetSoundRules(),
#if WITH_EDITOR
			.RemoveStaleParameters = [](Core::FSubsonicEventActionBase& Action)
			{
				return static_cast<FSubsonicEventAction_GeneratorSourcePlay&>(Action).Context.RemoveStaleParameters();
			},
			.PushAuditionValues = &GeneratorSourceActionPrivate::PushAuditionValues,
			.IsMetaSoundAsset = &GeneratorSourceActionPrivate::IsMetaSoundAsset,
			.SwitchToMetaSound = [](Core::FSubsonicEventActionBase& Action, UObject* MetaSound)
			{
				if (!static_cast<FSubsonicEventAction_GeneratorSourcePlay&>(Action).Context.SwitchToMetaSound(MetaSound))
				{
					return false;
				}
				SoundContainer::RemoveBindingsOutsideHeldKind(Action, *FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(), GeneratorSourceActionPrivate::MakeSoundKindPath());
				return true;
			},
			.SwitchToSounds = [](Core::FSubsonicEventActionBase& Action) -> FSoundContainer&
			{
				FSoundContainer& Sounds = static_cast<FSubsonicEventAction_GeneratorSourcePlay&>(Action).Context.SwitchToSounds();
				SoundContainer::RemoveBindingsOutsideHeldKind(Action, *FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(), GeneratorSourceActionPrivate::MakeSoundKindPath());
				return Sounds;
			}
#endif // WITH_EDITOR
		};
		return Consumer;
	}

#if WITH_EDITOR
	const FSlateBrush* FSubsonicEventAction_GeneratorSourcePlay::GetEditorIcon() const
	{
		const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
		if (ensureMsgf(SubsonicStyle, TEXT("Missing slate style 'SubsonicStyle'")))
		{
			return SubsonicStyle->GetBrush("SubsonicEditor.Speaker");
		}

		return Super::GetEditorIcon();
	}

	void FSubsonicEventAction_GeneratorSourcePlay::IsDataValid(const Core::FSubsonicEventCollectionDefinition& /*Definition*/, const Core::FSubsonicEvent& /*OwningEvent*/, int32 /*ActionIndex*/, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext) const
	{
		if (const FGeneratorSourcePlaySound_MetaSound* MetaSoundKind = Context.Sound.GetPtr<FGeneratorSourcePlaySound_MetaSound>())
		{
			GeneratorSourceActionPrivate::ValidateMetaSound(*this, *MetaSoundKind, OutValidationContext);
			return;
		}

		const FSoundContainer* Sounds = Context.FindSounds();
		if (!Sounds)
		{
			return;
		}

		// A binding on an entry's wave, on the entry, or on the entries or the container that hold it, can supply a wave
		// validation cannot see, which the play judges (see Execute).
		const auto IsWaveBound = [this](int32 EntryIndex)
		{
			static const FName SoundsPath = MakeSoundsPropertyPath();
			return SoundContainer::IsEntryWaveBound(*this, SoundsPath, EntryIndex);
		};
		SoundContainer::ValidateSounds(*Sounds, IsWaveBound, OutValidationContext);
		SoundContainer::ValidateContainerBindings(*this, MakeSoundsPropertyPath(), OutValidationContext);

		// The wave player loops only a wave it can seek back to the loop's start; any other plays once.
		bool bLoopsUnseekableWave = false;
		if (Sounds->PlaybackMode == ESoundContainerPlaybackMode::Loop)
		{
			for (const FSoundContainerEntry& Entry : Sounds->SoundData)
			{
				const USoundWave* Wave = UE::SoundContainer::LoadEntryWave(Entry);
				if (Wave && !Wave->IsSeekable())
				{
					bLoopsUnseekableWave = true;
					break;
				}
			}
		}

		if (bLoopsUnseekableWave)
		{
			OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
			{
				.Severity = Core::Validation::ESeverity::Warning,
				.Message = NSLOCTEXT("SubsonicEngine", "GeneratorSourcePlay_LoopNotSeekable",
					"Play Source's Playback Mode is Loop, but a SoundWave it plays cannot seek; that wave plays once instead."),
				.ProducerId = "ActionConfig"
			});
		}
	}

	bool FSubsonicEventAction_GeneratorSourcePlay::IsPropertyVisible(FName PropertyName) const
	{
		const bool bIsTriggerMode = PropertyName == GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, TriggerMode);
		const bool bIsMaxCount = PropertyName == GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, MaxCount);
		if (bIsTriggerMode || bIsMaxCount)
		{
			// Neither mode applies to a sound that plays until stopped, which the next play stops: a MetaSound that does not
			// declare the OneShot interface, or a container that loops. If a binding supplies the sound, then both show, since
			// a play can get a sound, and a playback mode, other than the binding's default.
			const FSoundContainer* Sounds = Context.FindSounds();
			if (!Sounds)
			{
				const USoundWave* MetaSound = GeneratorSourceActionPrivate::GetResidentSound(Context);
				return !GetBoundParameterForProperty(MakeMetaSoundPropertyPath()).IsNone() || !MetaSound || MetaSound->IsOneShot();
			}

			const FName SoundsPath = MakeSoundsPropertyPath();
			if (SoundContainer::IsContainerBound(*this, SoundsPath)
				|| (Sounds->IsMode<FSoundContainerMode_Single>() && SoundContainer::IsEntryWaveBound(*this, SoundsPath, 0)))
			{
				return true;
			}
			return Sounds->PlaybackMode != ESoundContainerPlaybackMode::Loop;
		}

		return Super::IsPropertyVisible(PropertyName);
	}

	bool FSubsonicEventAction_GeneratorSourcePlay::OnPostEditChange(const Core::FActionHandle& InHandle, bool bInIsInteractive, UObject* InOuter)
	{
		if (bInIsInteractive)
		{
			return false;
		}

		// After a switch of kinds, a binding inside the kind Context no longer holds names nothing.
		const bool bRemovedOtherKind = SoundContainer::RemoveBindingsOutsideHeldKind(*this, *StaticStruct(), GeneratorSourceActionPrivate::MakeSoundKindPath());
		FSoundContainer* Sounds = Context.FindMutableSounds();
		if (!Sounds)
		{
			return bRemovedOtherKind;
		}

		// A container a kind picker just made holds no data types yet, so it conforms to the action's rules.
		const bool bConformedNewContainer = !Sounds->ContainerData.IsValid();
		if (bConformedNewContainer)
		{
			Context.ConformSoundsToMode();
		}

		const FName SoundsPath = MakeSoundsPropertyPath();
		const bool bRemovedPastEntries = SoundContainer::RemoveBindingsPastEntries(*this, SoundsPath, Sounds->SoundData.Num());
		const bool bRemovedUnderContainer = SoundContainer::RemoveBindingsUnderBoundContainer(*this, SoundsPath);
		const bool bResetBoundWaveValues = SoundContainer::ResetValuesOfBoundWaves(*this, *Sounds, SoundsPath);
		const bool bRemovedLeftOutByLoop = SoundContainer::RemoveBindingsLeftOutByLoop(*this, *Sounds, SoundsPath);
		return bRemovedOtherKind || bConformedNewContainer || bRemovedPastEntries || bRemovedUnderContainer || bResetBoundWaveValues || bRemovedLeftOutByLoop;
	}

	void FSubsonicEventAction_GeneratorSourcePlay::OnPostLoad()
	{
		// Processes that can never execute MetaSound graphs (the cooker) can't initialize a MetaSound's resources, and
		// without them a preset may not yet list the inputs it inherits, so the parameters stay as saved.
		if (!Metasound::CanEverExecuteGraph())
		{
			return;
		}

		// Have to initialize parameters to ensure subsequent call to rebuild is acting with up-to-date sound instance.
		if (USoundWave* Sound = Context.GetSound())
		{
			Sound->InitResources();
		}

		Context.RepopulateInterfaceParameterMetadata();
		Context.RemoveStaleParameters();
	}
#endif // WITH_EDITOR

	void FSubsonicEventAction_GeneratorSourceSetParameters::Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSubsonicEventAction_GeneratorSourceSetParameters::Execute);

		using namespace UE::Subsonic::Core;

		static const FName HandlePath = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourceSetParameters, Handle);
		static const FName SourceParamsName = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourceSetParameters, SourceParameters);
		const FName HandleName = GetAudioHandleName(HandlePath);
		if (HandleName.IsNone())
		{
			return;
		}

		// ResolveParameter (vs GetParameter) overlays any per-bag-entry bindings inside
		// SourceParameters with their store values.
		FGeneratorSourceParameterStore Store = ResolveParameter<FGeneratorSourceParameterStore>(InContext, SourceParamsName);

		const FExecutorScopeKey ScopeKey(InExecutor);
		if (USubsonicGeneratorSourceDataStore* GeneratorSourceDataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey))
		{
			GeneratorSourceDataStore->SetParameters(ScopeKey, HandleName, MoveTemp(Store));
		}
	}

#if WITH_EDITOR
	const FSlateBrush* FSubsonicEventAction_GeneratorSourceSetParameters::GetEditorIcon() const
	{
		const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
		if (ensureMsgf(SubsonicStyle, TEXT("Missing slate style 'SubsonicStyle'")))
		{
			return SubsonicStyle->GetBrush("SubsonicEditor.Sliders");
		}

		return Super::GetEditorIcon();
	}

	FText FSubsonicEventAction_GeneratorSourceSetParameters::GetHeaderFormat() const
	{
		return NSLOCTEXT("SubsonicEngine", "GeneratorSourceSetParameters_Header", "{Type} on {Handle}");
	}

	void FSubsonicEventAction_GeneratorSourceSetParameters::IsDataValid(const Core::FSubsonicEventCollectionDefinition& /*Definition*/, const Core::FSubsonicEvent& /*OwningEvent*/, int32 /*ActionIndex*/, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext) const
	{
		// The owning event name and action index are stamped onto the finding by Validation::ValidateDefinition, which
		// also reports an unset handle.
		if (SourceParameters.IsEmpty())
		{
			OutValidationContext.Add(Core::Validation::FSubsonicDataValidationContext
			{
				.Severity = Core::Validation::ESeverity::Warning,
				.Message = NSLOCTEXT("SubsonicEngine", "GeneratorSourceSetParameters_NoParams", "Set Parameters (GeneratorSource) action has no parameters; it will do nothing."),
				.ProducerId = "ActionConfig"
			});
		}
	}
#endif // WITH_EDITOR

	void FSubsonicEventAction_GeneratorSourceStop::Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSubsonicEventAction_GeneratorSourceStop::Execute);

		using namespace UE::Subsonic::Core;

		static const FName HandlePath = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourceStop, Handle);
		static const FName ReleaseTimePropName = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourceStop, ReleaseTime);
		const FName HandleName = GetAudioHandleName(HandlePath);
		if (HandleName.IsNone())
		{
			return;
		}

		TOptional<float> StopReleaseTime;
		if (bOverrideReleaseTime)
		{
			StopReleaseTime = FMath::Max(0.0f, ResolveParameter<float>(InContext, ReleaseTimePropName));
		}

		const FExecutorScopeKey ScopeKey(InExecutor);
		if (USubsonicGeneratorSourceDataStore* GeneratorSourceDataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey))
		{
			GeneratorSourceDataStore->StopSound(ScopeKey, HandleName, StopReleaseTime);
		}
	}

#if WITH_EDITOR
	const FSlateBrush* FSubsonicEventAction_GeneratorSourceStop::GetEditorIcon() const
	{
		const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
		if (ensureMsgf(SubsonicStyle, TEXT("Missing slate style 'SubsonicStyle'")))
		{
			return SubsonicStyle->GetBrush("SubsonicEditor.Stop.Action");
		}

		return Super::GetEditorIcon();
	}
#endif // WITH_EDITOR
} // namespace UE::Subsonic
